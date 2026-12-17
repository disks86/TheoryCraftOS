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

#include "Gui/Controls/MapView.hpp"
#include "Graphics/DeviceScale.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Kernel/Thread.hpp"
#include "Maps/PlaceSearch.hpp"
#include "Utility/Move.hpp"

namespace gui {

using graphics::Vec2;

namespace {

constexpr int32_t kMargin = 96;                 // painted around what is shown (units), so that a small move shows no gap
constexpr int32_t kArrowPan = 80, kWheelSteps = 2, kKeySteps = maps::kZoomSteps;
constexpr int32_t kDoubleClickReach = 4;
constexpr uint8_t kHomeKey = 0x4A;
constexpr uint32_t kMaxPainted = 8000;          // pixels each way
constexpr uint32_t kPin = 0xFFD03030, kWhite = 0xFFFFFFFF;      // (parts of the map, which looks the same in every theme)
constexpr StringView kCredit = "(C) OpenStreetMap contributors, Protomaps";

int32_t nearest(double v) { return v >= 2e9 ? 2000000000 : v <= -2e9 ? -2000000000 : static_cast<int32_t>(v < 0 ? v - 0.5 : v + 0.5); }

Rect2D intersection(const Rect2D& a, const Rect2D& b) {
  const int64_t x0 = a.x > b.x ? a.x : b.x, y0 = a.y > b.y ? a.y : b.y, ax = int64_t{a.x} + a.width, bx = int64_t{b.x} + b.width, ay = int64_t{a.y} + a.height, by = int64_t{b.y} + b.height;
  const int64_t x1 = ax < bx ? ax : bx, y1 = ay < by ? ay : by;
  return x1 <= x0 || y1 <= y0 ? Rect2D{} : Rect2D{static_cast<int32_t>(x0), static_cast<int32_t>(y0), static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0)};
}

}  // namespace

MapView::MapView(allocators::IAllocator& a) : Control(a), hint_(a), pin_name_(a), archives_(a), painter_(a) {}

MapView::~MapView() {
  {
    kernel::ScopedMutex guard(lock_);
    closing_ = true, wished_ = false;
  }
  __atomic_store_n(&stop_, true, __ATOMIC_RELAXED);
  while (__atomic_load_n(&threads_, __ATOMIC_ACQUIRE) != 0) kernel::sleep_us(1000);
}

// ---- what is looked at --------------------------------------------------------------------------------------------------------------------------------

uint32_t MapView::scale() const {
  const Window* w = window();
  if (!w) return 100;
  const Point o = window_origin();
  const uint32_t here = w->scale_at(o.x + static_cast<int32_t>(bounds_.width / 2), o.y + static_cast<int32_t>(bounds_.height / 2));
  return here ? here : 100;
}

int32_t MapView::device(int32_t units) const { return graphics::units_to_device(units, camera_.scale_percent); }

void MapView::set_maps(ArrayView<const SharedPointer<maps::MapArchive>> archives) {
  {
    UiGuard lock(this);
    kernel::ScopedMutex guard(lock_);
    archives_.clear();
    for (const SharedPointer<maps::MapArchive>& a : archives) (void)archives_.push_back(a);
    map_count_ = archives_.count();
    ++maps_serial_;
    wished_ = working_;      // (a thread that paints now takes the new maps at once, whether there is anything to paint or not)
    if (wished_) wish_ = asked_, wish_.maps = maps_serial_, asked_ = wish_;
    __atomic_store_n(&stop_, true, __ATOMIC_RELAXED);
    if (!working_) {
      // Nobody paints: the maps are let go here.
      painter_.maps().clear();
      painter_.maps_changed();
      painter_maps_ = 0;
    }
  }
  invalidate();
}

void MapView::changed() {
  camera_.settle(static_cast<uint32_t>(device(static_cast<int32_t>(bounds_.height))));
  invalidate();
  fire(view_handler_);
}

void MapView::set_camera(const maps::MapCamera& camera) {
  UiGuard lock(this);
  const uint32_t percent = camera_.scale_percent;
  camera_ = camera;
  camera_.scale_percent = percent;
  changed();
}

void MapView::go_to(const maps::WorldPoint& place, uint32_t zoom) {
  UiGuard lock(this);
  camera_.center = place;
  camera_.step = static_cast<int32_t>(zoom) * maps::kZoomSteps;
  changed();
}

void MapView::show_area(const maps::GeoBounds& area) {
  UiGuard lock(this);
  camera_.show(area, static_cast<uint32_t>(device(static_cast<int32_t>(bounds_.width))), static_cast<uint32_t>(device(static_cast<int32_t>(bounds_.height))));
  changed();
}

maps::WorldPoint MapView::place_at(int32_t x, int32_t y) const {
  const double percent = camera_.scale_percent / 100.0;
  maps::WorldPoint p = camera_.at(x * percent, y * percent, static_cast<uint32_t>(device(static_cast<int32_t>(bounds_.width))), static_cast<uint32_t>(device(static_cast<int32_t>(bounds_.height))));
  p.x = p.x < 0 ? p.x + 1 : p.x >= 1 ? p.x - 1 : p.x;
  p.y = p.y < 0 ? 0 : p.y > 1 ? 1 : p.y;
  return p;
}

maps::GeoBounds MapView::visible_area() const {
  const maps::GeoPoint a = maps::to_geo(place_at(0, 0)), b = maps::to_geo(place_at(static_cast<int32_t>(bounds_.width), static_cast<int32_t>(bounds_.height)));
  const bool all = camera_.world_side() <= device(static_cast<int32_t>(bounds_.width));
  return {all ? -180 : a.longitude, b.latitude, all ? 180 : b.longitude, a.latitude};
}

void MapView::zoom_at(int32_t steps, int32_t x, int32_t y) {
  // The place under the pointer stays there.
  const maps::WorldPoint fixed = place_at(x, y);
  camera_.step += steps;
  camera_.settle(static_cast<uint32_t>(device(static_cast<int32_t>(bounds_.height))));
  const maps::WorldPoint now = place_at(x, y);
  camera_.center.x += fixed.x - now.x;
  camera_.center.y += fixed.y - now.y;
  changed();
}

void MapView::zoom_by(int32_t steps) {
  UiGuard lock(this);
  zoom_at(steps, static_cast<int32_t>(bounds_.width / 2), static_cast<int32_t>(bounds_.height / 2));
}

bool MapView::can_zoom_out() const {
  maps::MapCamera farther = camera_;
  farther.step -= 1;
  farther.settle(static_cast<uint32_t>(device(static_cast<int32_t>(bounds_.height))));
  return farther.step < camera_.step;
}

void MapView::pan(int32_t dx, int32_t dy) {
  UiGuard lock(this);
  const double percent = camera_.scale_percent / 100.0;
  camera_.move(dx * percent, dy * percent);
  changed();
}

void MapView::set_pin(const maps::WorldPoint& place, StringView name) {
  UiGuard lock(this);
  pin_ = place, pinned_ = true;
  (void)pin_name_.assign(name);
  invalidate();
}

void MapView::clear_pin() {
  UiGuard lock(this);
  pinned_ = false;
  invalidate();
}

// ---- the thread ---------------------------------------------------------------------------------------------------------------------------------------

void MapView::ask(const Wish& wish) {
  {
    kernel::ScopedMutex guard(lock_);
    if (closing_ || asked_ == wish) return;
    // A picture of another size of the world is of no use; one from before a small move is better than none.
    if (working_ && working_camera_.step != wish.camera.step) __atomic_store_n(&stop_, true, __ATOMIC_RELAXED);
    wish_ = asked_ = wish;
    wished_ = true;
    if (working_) return;
    working_ = true;
    __atomic_fetch_add(&threads_, 1u, __ATOMIC_ACQ_REL);
  }
  kernel::Thread* thread = kernel::running() ? kernel::spawn(&MapView::thread_main, this, "map-paint") : nullptr;
  if (thread) kernel::detach(thread);
  else work();
}

void MapView::work() {
  while (true) {
    Wish wish;
    bool go = false;
    {
      kernel::ScopedMutex guard(lock_);
      go = wished_ && !closing_;
      if (go) {
        wish = wish_;
        wished_ = false;
        working_camera_ = wish.camera;
        __atomic_store_n(&stop_, false, __ATOMIC_RELAXED);
        if (painter_maps_ != maps_serial_) {
          painter_.maps().clear();
          painter_.maps_changed();
          for (const SharedPointer<maps::MapArchive>& a : archives_.view()) (void)painter_.maps().add(a);
          painter_maps_ = maps_serial_;
        }
      } else {
        working_ = false;
      }
    }
    if (!go) break;
    SharedPointer<Picture> picture = util::move(spare_);
    if (!picture) picture = SharedPointer<Picture>::make(allocator(), allocator());
    const bool good = picture && painter_.paint(wish.camera, wish.width, wish.height, &stop_, &picture->pixels, &picture->names);
    if (good) {
      picture->camera = wish.camera;
      kernel::ScopedMutex guard(lock_);
      SharedPointer<Picture> old = util::move(picture_);
      picture_ = util::move(picture);
      picture = util::move(old);
    }
    if (picture && picture.use_count() == 1) spare_ = util::move(picture);      // (nobody draws it: its memory is used again)
    if (good) invalidate();
  }
  __atomic_fetch_sub(&threads_, 1u, __ATOMIC_ACQ_REL);      // (the last thing done with `this`)
}

bool MapView::names(String* out) const {
  kernel::ScopedMutex guard(lock_);
  return picture_ ? out->assign(picture_->names) : (out->clear(), true);
}

bool MapView::painting() const {
  kernel::ScopedMutex guard(lock_);
  return wished_ || working_;
}

// ---- showing ------------------------------------------------------------------------------------------------------------------------------------------

void MapView::layout() {
  Control::layout();
  const uint32_t percent = scale();
  if (percent != camera_.scale_percent) camera_.scale_percent = percent;
  camera_.settle(static_cast<uint32_t>(device(static_cast<int32_t>(bounds_.height))));
}

void MapView::draw(Painter& painter, const Picture& picture) {
  // Where the picture's middle lies now, in the units of the view.
  const double percent = camera_.scale_percent / 100.0;
  const Vec2 middle = camera_.pixel_of(picture.camera.center, static_cast<uint32_t>(device(static_cast<int32_t>(bounds_.width))), static_cast<uint32_t>(device(static_cast<int32_t>(bounds_.height))));
  const double larger = camera_.world_side() / picture.camera.world_side();
  const double pw = picture.pixels.width(), ph = picture.pixels.height();
  graphics::IRenderer2D& r = painter.renderer();
  const uint32_t views = r.device_views();
  for (uint32_t i = 0; i < views; ++i) {
    graphics::DeviceView v;
    if (!r.device_view(i, &v)) continue;
    const int32_t ox = painter.origin_x() - v.origin_x, oy = painter.origin_y() - v.origin_y;
    if (v.percent == camera_.scale_percent && larger == 1) {      // pixel for pixel
      const int32_t ax = graphics::units_to_device(ox, v.percent), ay = graphics::units_to_device(oy, v.percent);
      const Rect2D here{ax, ay, static_cast<uint32_t>(graphics::units_to_device(ox + static_cast<int32_t>(bounds_.width), v.percent) - ax), static_cast<uint32_t>(graphics::units_to_device(oy + static_cast<int32_t>(bounds_.height), v.percent) - ay)};
      const Rect2D whole{ax + nearest(static_cast<double>(middle.x) - pw / 2), ay + nearest(static_cast<double>(middle.y) - ph / 2), static_cast<uint32_t>(picture.pixels.width()), static_cast<uint32_t>(picture.pixels.height())};
      const Rect2D part = intersection(here, whole);
      if (part.width) v.device->draw_image(picture.pixels.surface(), {part.x - whole.x, part.y - whole.y, part.width, part.height}, part.x, part.y);
      continue;
    }
    // Another zoom or another monitor: stretched until there is a better one.
    const double k = larger / percent;      // units a pixel of the picture
    const double left = static_cast<double>(middle.x) / percent - pw * k / 2, top = static_cast<double>(middle.y) / percent - ph * k / 2;
    const Rect2D whole{nearest(left), nearest(top), static_cast<uint32_t>(nearest(pw * k)), static_cast<uint32_t>(nearest(ph * k))};
    const Rect2D part = intersection({0, 0, bounds_.width, bounds_.height}, whole);
    if (part.width == 0) continue;
    const graphics::RectF from{static_cast<float>((part.x - left) / k), static_cast<float>((part.y - top) / k), static_cast<float>(part.width / k), static_cast<float>(part.height / k)};
    const float right = from.x + from.width, bottom = from.y + from.height;
    const float x0 = from.x < 0 ? 0 : from.x, y0 = from.y < 0 ? 0 : from.y, x1 = right > static_cast<float>(pw) ? static_cast<float>(pw) : right, y1 = bottom > static_cast<float>(ph) ? static_cast<float>(ph) : bottom;
    if (x1 - x0 < 0.01f || y1 - y0 < 0.01f) continue;
    v.units->draw_image_scaled(picture.pixels.surface(), {x0, y0, x1 - x0, y1 - y0}, {painter.origin_x() + part.x, painter.origin_y() + part.y, part.width, part.height}, graphics::ImageFilter::Bilinear);
  }
}

bool MapView::scale_bar(String* text, int32_t* width) const {
  const double latitude = maps::to_geo(camera_.center).latitude;
  const double unit = maps::world_metres(latitude) / (camera_.world_side() * 100 / camera_.scale_percent);      // metres
  uint64_t length = 1;
  static constexpr uint32_t kTimes[] = {2, 5, 10};
  uint64_t ten = 1;
  for (bool more = true; more && ten < 100000000;) {
    for (const uint32_t t : kTimes) {
      more = static_cast<double>(ten * t) <= unit * 110;
      if (!more) break;
      length = ten * t;
    }
    ten *= 10;
  }
  *width = nearest(static_cast<double>(length) / unit);
  const bool km = length >= 1000;
  return text->append_uint(km ? length / 1000 : length) && text->append(km ? " km" : " m");
}

void MapView::paint(Painter& painter) {
  const Rect2D all{0, 0, bounds_.width, bounds_.height};
  const Theme& t = painter.theme();
  painter.fill(all, has_maps() ? maps::kNoMapColor : t.field);
  if (bounds_.width < 8 || bounds_.height < 8) return;
  const int32_t w = static_cast<int32_t>(bounds_.width), h = static_cast<int32_t>(bounds_.height);
  if (!has_maps()) {
    painter.text_centered(all, hint_, t.text);
    painter.bevel(all, true);
    if (focused()) painter.focus_frame({2, 2, bounds_.width - 4, bounds_.height - 4});
    return;
  }
  const uint32_t pw = static_cast<uint32_t>(device(w + 2 * kMargin)), ph = static_cast<uint32_t>(device(h + 2 * kMargin));
  Wish wish;
  wish.camera = camera_;
  wish.width = pw < kMaxPainted ? pw : kMaxPainted, wish.height = ph < kMaxPainted ? ph : kMaxPainted;
  SharedPointer<Picture> picture;
  {
    kernel::ScopedMutex guard(lock_);
    wish.maps = maps_serial_;
  }
  ask(wish);
  {
    kernel::ScopedMutex guard(lock_);
    picture = picture_;
  }
  if (picture) draw(painter, *picture);

  if (pinned_) {
    const Vec2 p = camera_.pixel_of(pin_, static_cast<uint32_t>(device(w)), static_cast<uint32_t>(device(h)));
    const int32_t x = nearest(static_cast<double>(p.x) * 100 / camera_.scale_percent), y = nearest(static_cast<double>(p.y) * 100 / camera_.scale_percent);
    if (x > -200 && y > -40 && x < w + 200 && y < h + 40) {
      graphics::IRenderer2D& r = painter.renderer();
      const int32_t ax = painter.origin_x() + x, ay = painter.origin_y() + y;
      const auto corner = [](int32_t cx, int32_t cy) { return Vec2{static_cast<float>(cx), static_cast<float>(cy)}; };
      r.fill_triangle(corner(ax - 8, ay - 15), corner(ax + 9, ay - 15), corner(ax, ay + 2), kWhite);
      r.fill_circle(ax, ay - 18, 10, kWhite);
      r.fill_triangle(corner(ax - 6, ay - 15), corner(ax + 7, ay - 15), corner(ax, ay - 1), kPin);
      r.fill_circle(ax, ay - 18, 8, kPin);
      r.fill_circle(ax, ay - 18, 3, kWhite);
      const int32_t tw = Painter::text_width(pin_name_);
      if (tw > 0) {
        painter.fill({x - tw / 2 - 4, y - 48, static_cast<uint32_t>(tw + 8), 18}, t.field);
        painter.text(x - tw / 2, y - 47, pin_name_, t.text);
      }
    }
  }
  // How far things are, and whose work the map is.
  String text(allocator());
  int32_t bar = 0;
  if (scale_bar(&text, &bar) && h > 60) {
    const int32_t tw = Painter::text_width(text), plate = (bar > tw ? bar : tw) + 12;
    painter.fill({4, h - 30, static_cast<uint32_t>(plate), 26}, t.field);
    painter.text(10, h - 29, text, t.text);
    painter.fill({10, h - 9, static_cast<uint32_t>(bar), 2}, t.text);
    painter.fill({10, h - 13, 1, 6}, t.text);
    painter.fill({10 + bar - 1, h - 13, 1, 6}, t.text);
    const int32_t credit = Painter::text_width(kCredit);
    if (plate + credit + 24 < w) {
      painter.fill({w - credit - 12, h - 22, static_cast<uint32_t>(credit + 8), 18}, t.field);
      painter.text(w - credit - 8, h - 21, kCredit, t.text);
    }
  }
  painter.bevel(all, true);
  if (focused()) painter.focus_frame({2, 2, bounds_.width - 4, bounds_.height - 4});
}

// ---- the mouse and the keys ---------------------------------------------------------------------------------------------------------------------------

void MapView::on_mouse_down(const MouseArgs& args) {
  if (args.button != MouseButton::Left || !has_maps()) return;
  const uint64_t now = clock_ ? *clock_ : 0;
  const auto close = [](int32_t a, int32_t b) { return a - b <= kDoubleClickReach && b - a <= kDoubleClickReach; };
  if (clock_ && press_us_ && now - press_us_ <= kDoubleClickUs && close(args.x, press_x_) && close(args.y, press_y_)) {
    press_us_ = 0;
    zoom_at(kKeySteps, args.x, args.y);
    return;
  }
  press_us_ = now, press_x_ = args.x, press_y_ = args.y;
  dragging_ = true;
  drag_x_ = args.x, drag_y_ = args.y;
}

void MapView::on_mouse_move(const MouseArgs& args) {
  if (!dragging_ || (args.x == drag_x_ && args.y == drag_y_)) return;
  const int32_t dx = drag_x_ - args.x, dy = drag_y_ - args.y;
  drag_x_ = args.x, drag_y_ = args.y;
  pan(dx, dy);
}

void MapView::on_mouse_up(const MouseArgs& args) {
  if (args.button == MouseButton::Left) dragging_ = false;
}

void MapView::on_mouse_wheel(const MouseArgs& args) {
  if (!has_maps() || args.wheel == 0) return;
  zoom_at(args.wheel > 0 ? kWheelSteps : -kWheelSteps, args.x, args.y);
}

bool MapView::on_key(const KeyArgs& args) {
  using namespace hardware;
  if (!has_maps() || (args.modifiers & (modifier::kControl | modifier::kLeftAlt | modifier::kRightAlt)) != 0) return false;
  const int32_t page = static_cast<int32_t>(bounds_.height) * 3 / 4;
  switch (args.usage) {
    case key::kLeft: pan(-kArrowPan, 0); return true;
    case key::kRight: pan(kArrowPan, 0); return true;
    case key::kUp: pan(0, -kArrowPan); return true;
    case key::kDown: pan(0, kArrowPan); return true;
    case key::kPageUp: pan(0, -page); return true;
    case key::kPageDown: pan(0, page); return true;
    case kHomeKey: fire(home_handler_); return true;
    default: break;
  }
  switch (args.character) {
    case '+':
    case '=': zoom_by(kKeySteps); return true;
    case '-':
    case '_': zoom_by(-kKeySteps); return true;
    default: return false;
  }
}

void MapView::prepare_context_menu(int32_t x, int32_t y) {
  dragging_ = false;
  menu_place_ = place_at(x, y);
}

void MapView::describe(ControlDescription* out) const {
  out->is("map");
  out->read_only = true;
  String text(allocator()), written(allocator());
  if (!has_maps()) {
    out->holds(hint_);
    return;
  }
  (void)maps::write_position(maps::to_geo(camera_.center), &text);
  int32_t bar = 0;
  (void)(text.append(" in the middle, zoom ") && text.append_int(camera_.step / maps::kZoomSteps) && text.append(", "));
  (void)(scale_bar(&text, &bar) && text.append(" are ") && text.append_int(bar) && text.append(" units on the screen."));
  if (pinned_) (void)(text.append(" A pin marks ") && text.append(pin_name_) && text.push_back('.'));
  if (names(&written) && !written.empty()) (void)(text.append(" Names on the map:\n") && text.append(written));
  out->holds(text);
}

}  // namespace gui
