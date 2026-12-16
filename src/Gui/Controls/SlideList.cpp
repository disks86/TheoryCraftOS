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

#include "Gui/Controls/SlideList.hpp"

#include "Graphics/Graphics2D/Software/SoftwareRenderer2D.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Utility/AllocatedView.hpp"

namespace gui {

using presentation::SlidePainter;

namespace {

constexpr int32_t kWheelStep = 48;
constexpr int32_t absolute(int32_t v) { return v < 0 ? -v : v; }

}  // namespace

SlideList::SlideList(allocators::IAllocator& allocator, presentation::Deck& deck, font::FontSet& fonts)
    : Control(allocator), deck_(deck), painter_(allocator, fonts), vscroll_(allocator, Orientation::Vertical), thumbs_(allocator) {
  vscroll_.on_value_changed(Handler::immediate(&SlideList::scrolled, this));
  vscroll_.set_step(kWheelStep);
  add(&vscroll_);
  vscroll_.set_visible(false);
}

SlideList::~SlideList() {
  for (Thumb& thumb : thumbs_.view()) release_view(allocator(), thumb.pixels);
  release_view(allocator(), scratch_);
}

// --- Geometry ----------------------------------------------------------------------------------------------------------------------------

int32_t SlideList::thumb_height() const {
  const int64_t height = int64_t{kThumbWidth} * deck_.height() / deck_.width();
  return static_cast<int32_t>(height < 16 ? 16 : height > 4 * kThumbWidth ? 4 * kThumbWidth : height);
}

Rect2D SlideList::body_rect() const {
  const int32_t w = static_cast<int32_t>(bounds_.width) - 2 * kBorder - (show_bar_ ? ScrollBar::kThickness : 0), h = static_cast<int32_t>(bounds_.height) - 2 * kBorder;
  return {kBorder, kBorder, static_cast<uint32_t>(w > 0 ? w : 0), static_cast<uint32_t>(h > 0 ? h : 0)};
}

Rect2D SlideList::item_rect(uint32_t index) const {
  const Rect2D body = body_rect();
  return {body.x, body.y + kPad / 2 + static_cast<int32_t>(index) * row_height() - scroll_, body.width, static_cast<uint32_t>(row_height())};
}

int32_t SlideList::index_at(int32_t x, int32_t y) const {
  const Rect2D body = body_rect();
  if (!contains(body, x, y)) return -1;
  const int32_t offset = y - body.y - kPad / 2 + scroll_;
  if (offset < 0) return -1;
  const int32_t index = offset / row_height();
  return index < static_cast<int32_t>(deck_.slide_count()) ? index : -1;
}

int32_t SlideList::drop_index(int32_t y) const {
  const int32_t offset = y - body_rect().y - kPad / 2 + scroll_ + row_height() / 2;
  const int32_t index = offset < 0 ? 0 : offset / row_height();
  const int32_t count = static_cast<int32_t>(deck_.slide_count());
  return index > count ? count : index;
}

void SlideList::update_scroll_bar() {
  const int32_t full = static_cast<int32_t>(bounds_.height) - 2 * kBorder;
  show_bar_ = total_height() > full && full > 0;
  const int32_t page = full > 0 ? full : 1;
  const int32_t max = total_height() > page ? total_height() - page : 0;
  scroll_ = scroll_ < 0 ? 0 : scroll_ > max ? max : scroll_;
  syncing_ = true;
  vscroll_.set_metrics(total_height(), page);
  vscroll_.set_value(scroll_);
  syncing_ = false;
  if (vscroll_.visible() != show_bar_) vscroll_.set_visible(show_bar_);
}

void SlideList::scrolled(void* self, Control&) {
  auto* list = static_cast<SlideList*>(self);
  if (list->syncing_) return;
  list->scroll_ = list->vscroll_.value();
  list->invalidate();
}

void SlideList::layout() {
  update_scroll_bar();
  const int32_t w = static_cast<int32_t>(bounds_.width), h = static_cast<int32_t>(bounds_.height) - 2 * kBorder;
  place(vscroll_, {w - kBorder - ScrollBar::kThickness, kBorder, static_cast<uint32_t>(ScrollBar::kThickness), static_cast<uint32_t>(h > 0 ? h : 0)});
  Control::layout();
}

void SlideList::ensure_visible(uint32_t index) {
  update_scroll_bar();
  const int32_t top = kPad / 2 + static_cast<int32_t>(index) * row_height(), bottom = top + row_height();
  const int32_t page = static_cast<int32_t>(body_rect().height);
  if (top < scroll_) scroll_ = top - kPad / 2;
  else if (bottom > scroll_ + page) scroll_ = bottom + kPad / 2 - page;
  update_scroll_bar();
}

// --- The selection ----------------------------------------------------------------------------------------------------------------------

void SlideList::select(uint32_t index) {
  UiGuard lock(this);
  const uint32_t count = deck_.slide_count();
  selected_ = count == 0 ? 0 : index < count ? index : count - 1;
  ensure_visible(selected_);
  invalidate();
}

void SlideList::deck_changed() {
  UiGuard lock(this);
  const uint32_t count = deck_.slide_count();
  selected_ = count == 0 ? 0 : selected_ < count ? selected_ : count - 1;
  pressed_ = dragging_ = false;
  update_scroll_bar();
  invalidate();
}

void SlideList::pick(uint32_t index) {
  const uint32_t count = deck_.slide_count();
  if (count == 0) return;
  const uint32_t wanted = index < count ? index : count - 1;
  const bool other = wanted != selected_;
  selected_ = wanted;
  ensure_visible(selected_);
  invalidate();
  if (other) fire(selection_changed_);
}

// --- The pictures -----------------------------------------------------------------------------------------------------------------------

const SlideList::Thumb* SlideList::thumb_of(const presentation::Slide& slide) {
  ++tick_;
  const uint32_t width = kThumbWidth, height = static_cast<uint32_t>(thumb_height());
  Thumb* oldest = nullptr;
  for (Thumb& thumb : thumbs_.view()) {
    if (thumb.revision == slide.revision() && thumb.width == width && thumb.height == height) {
      thumb.used = tick_;
      return &thumb;
    }
    if (!oldest || thumb.used < oldest->used) oldest = &thumb;
  }
  // The slide is drawn at the smallest zoom the painter has (a quarter of its size, or what fits twice the picture) and then made
  // smaller, which also smooths it.
  const SlidePainter::PixelBox least = SlidePainter::pixel_box(presentation::Box{0, 0, deck_.width(), deck_.height()}, SlidePainter::kMinZoom);
  const uint32_t wide = static_cast<uint32_t>(least.width) > 2 * width ? static_cast<uint32_t>(least.width) : 2 * width;
  const uint32_t tall = static_cast<uint32_t>(least.height) > 2 * height ? static_cast<uint32_t>(least.height) : 2 * height;
  if (scratch_.empty() || scratch_width_ != wide || scratch_height_ != tall) {
    release_view(allocator(), scratch_);
    scratch_ = allocate_view<uint32_t>(allocator(), uint64_t{wide} * tall);
    if (scratch_.empty()) [[unlikely]] return nullptr;
    scratch_width_ = wide;
    scratch_height_ = tall;
  }
  graphics::Surface large;
  large.pixels = scratch_;
  large.width = large.pitch = wide;
  large.height = tall;
  if (!painter_.render(large, deck_, slide)) [[unlikely]] return nullptr;
  const uint32_t zoom = SlidePainter::fit_zoom(deck_, static_cast<int32_t>(wide), static_cast<int32_t>(tall));
  const SlidePainter::PixelBox drawn = SlidePainter::pixel_box(presentation::Box{0, 0, deck_.width(), deck_.height()}, zoom);

  Thumb* target = nullptr;
  if (thumbs_.count() < kMaxThumbs) {
    Thumb made;
    made.pixels = allocate_view<uint32_t>(allocator(), uint64_t{width} * height);
    if (made.pixels.empty()) [[unlikely]] return nullptr;
    made.width = width;
    made.height = height;
    if (!thumbs_.push_back(made)) [[unlikely]] {
      release_view(allocator(), made.pixels);
      return nullptr;
    }
    target = &thumbs_[thumbs_.count() - 1];
  } else {
    target = oldest;
    if (target->width != width || target->height != height) {
      release_view(allocator(), target->pixels);
      target->pixels = allocate_view<uint32_t>(allocator(), uint64_t{width} * height);
      target->width = target->pixels.empty() ? 0 : width;
      target->height = target->pixels.empty() ? 0 : height;
      target->revision = 0;
      if (target->pixels.empty()) [[unlikely]] return nullptr;
    }
  }
  graphics::Surface small;
  small.pixels = target->pixels;
  small.width = small.pitch = width;
  small.height = height;
  graphics::SoftwareRenderer2D renderer(small);
  renderer.set_blend(graphics::BlendMode::Replace);
  renderer.draw_image_scaled(large, graphics::RectF{0, 0, static_cast<float>(drawn.width), static_cast<float>(drawn.height)}, Rect2D{0, 0, width, height},
                             graphics::ImageFilter::Bilinear);
  target->revision = slide.revision();
  target->used = tick_;
  return target;
}

// --- Painting ---------------------------------------------------------------------------------------------------------------------------

void SlideList::paint(Painter& painter) {
  const Theme& t = painter.theme();
  const Rect2D all{0, 0, bounds_.width, bounds_.height};
  painter.fill(all, t.field);
  painter.bevel(all, true);
  const Rect2D body = body_rect();
  painter.push_frame(body);
  if (!painter.clip_empty()) {
    const int32_t thumb_h = thumb_height(), height = static_cast<int32_t>(body.height);
    const uint32_t count = deck_.slide_count();
    const uint32_t first = scroll_ > kPad ? static_cast<uint32_t>((scroll_ - kPad / 2) / row_height()) : 0;
    for (uint32_t index = first; index < count; ++index) {
      const int32_t top = kPad / 2 + static_cast<int32_t>(index) * row_height() - scroll_;
      if (top >= height) break;
      const bool chosen = index == selected_;
      const Rect2D row{0, top, body.width, static_cast<uint32_t>(row_height())};
      if (chosen) painter.fill(row, focused() ? t.selection : t.shadow);
      // The number, right against the picture.
      char digits[12];
      uint32_t length = 0;
      for (uint32_t number = index + 1; number != 0 && length < sizeof(digits); number /= 10) digits[length++] = static_cast<char>('0' + number % 10);
      for (uint32_t i = 0; i < length / 2; ++i) {
        const char held = digits[i];
        digits[i] = digits[length - 1 - i];
        digits[length - 1 - i] = held;
      }
      const StringView number(digits, length);
      painter.text(kNumberWidth - 4 - Painter::text_width(number), top + kPad / 2, number, chosen ? t.selection_text : t.text);
      const Rect2D picture{kNumberWidth, top + kPad / 2, static_cast<uint32_t>(kThumbWidth), static_cast<uint32_t>(thumb_h)};
      const presentation::Slide& slide = deck_.slide(index);
      if (const Thumb* thumb = thumb_of(slide)) {
        graphics::Surface surface;
        surface.pixels = thumb->pixels;
        surface.width = surface.pitch = thumb->width;
        surface.height = thumb->height;
        painter.image(surface, Rect2D{0, 0, thumb->width, thumb->height}, picture.x, picture.y);
      } else {
        painter.fill(picture, slide.background | 0xFF000000u);
      }
      painter.outline({picture.x - 1, picture.y - 1, picture.width + 2, picture.height + 2}, t.dark);
      if (chosen && focused()) painter.focus_frame({row.x + 1, row.y + 1, row.width > 2 ? row.width - 2 : 0, row.height > 2 ? row.height - 2 : 0});
    }
    // Where the slide being dragged would go.
    if (dragging_ && drop_ >= 0) {
      const int32_t y = kPad / 2 + drop_ * row_height() - scroll_ - 1;
      painter.fill({2, y, body.width > 4 ? body.width - 4 : 0, 3}, t.text);
    }
  }
  painter.pop_frame();
}

// --- Input ------------------------------------------------------------------------------------------------------------------------------

void SlideList::prepare_context_menu(int32_t x, int32_t y) {
  const int32_t index = x < 0 || y < 0 ? -1 : index_at(x, y);
  if (index >= 0) pick(static_cast<uint32_t>(index));
}

void SlideList::on_mouse_down(const MouseArgs& args) {
  if (args.button != MouseButton::Left) return;
  const int32_t index = index_at(args.x, args.y);
  if (index < 0) return;
  const uint64_t now = clock_ ? *clock_ : 0;
  const bool twice = clock_ && last_click_index_ == static_cast<uint32_t>(index) && now - last_click_us_ <= kDoubleClickUs;
  last_click_index_ = twice ? UINT32_MAX : static_cast<uint32_t>(index);
  last_click_us_ = now;
  pick(static_cast<uint32_t>(index));
  if (twice) {
    fire(activated_);
    return;
  }
  pressed_ = true;
  dragging_ = false;
  press_y_ = args.y;
}

void SlideList::on_mouse_move(const MouseArgs& args) {
  if (!pressed_) return;
  if (!dragging_ && absolute(args.y - press_y_) <= kDragSlack) return;
  dragging_ = deck_.slide_count() > 1;
  const int32_t drop = drop_index(args.y);
  if (drop == drop_) return;
  drop_ = drop;
  invalidate();
}

void SlideList::on_mouse_up(const MouseArgs&) {
  const bool dropped = dragging_ && drop_ >= 0;
  pressed_ = dragging_ = false;
  invalidate();
  if (!dropped) return;
  // The slide goes to stand before the row `drop_`: once it is taken out, the rows after it are one further up.
  const uint32_t from = selected_, before = static_cast<uint32_t>(drop_);
  const uint32_t to = before > from ? before - 1 : before;
  drop_ = -1;
  if (to == from) return;
  move_from_ = from;
  move_to_ = to;
  fire(move_requested_);
}

void SlideList::on_mouse_wheel(const MouseArgs& args) {
  scroll_ += args.wheel > 0 ? -kWheelStep : args.wheel < 0 ? kWheelStep : 0;
  update_scroll_bar();
  invalidate();
}

bool SlideList::on_key(const KeyArgs& args) {
  using namespace hardware;
  const uint32_t count = deck_.slide_count();
  if (count == 0) return false;
  const bool ctrl = (args.modifiers & modifier::kControl) != 0;
  if (dragging_ && args.usage == key::kEscape) {   // Escape gives a drag up
    pressed_ = dragging_ = false;
    drop_ = -1;
    invalidate();
    return true;
  }
  const int32_t page = static_cast<int32_t>(body_rect().height) / row_height();
  const int32_t rows = page > 1 ? page - 1 : 1;
  switch (args.usage) {
    case key::kUp:
      if (ctrl) {
        if (selected_ == 0) return true;
        move_from_ = selected_;
        move_to_ = selected_ - 1;
        fire(move_requested_);
      } else {
        pick(selected_ > 0 ? selected_ - 1 : 0);
      }
      return true;
    case key::kDown:
      if (ctrl) {
        if (selected_ + 1 >= count) return true;
        move_from_ = selected_;
        move_to_ = selected_ + 1;
        fire(move_requested_);
      } else {
        pick(selected_ + 1);
      }
      return true;
    case 0x4A: pick(0); return true;                                                                              // Home
    case 0x4D: pick(count - 1); return true;                                                                      // End
    case 0x4B: pick(selected_ > static_cast<uint32_t>(rows) ? selected_ - static_cast<uint32_t>(rows) : 0); return true;   // Page Up
    case 0x4E: pick(selected_ + static_cast<uint32_t>(rows)); return true;                                         // Page Down
    case key::kEnter: fire(activated_); return true;
    case key::kDelete: fire(delete_requested_); return true;
    default: return false;
  }
}

void SlideList::describe(ControlDescription* out) const {
  out->is("slide list");
  String name(allocator());
  const Rect2D body = body_rect();
  for (uint32_t i = 0; i < deck_.slide_count() && out->wants_more(); ++i) {
    if (!name.assign("Slide ") || !name.append_uint(uint64_t{i} + 1)) continue;
    if (ControlDescription::Part* p = out->add(name, intersect(item_rect(i), body), i)) p->selected = i == selected_;
  }
}

}  // namespace gui
