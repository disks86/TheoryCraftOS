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

#include "Dom/Form.hpp"
#include "Gui/Controls/PageView.hpp"
#include "Gui/ClipboardText.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Paint/DisplayPainter.hpp"

namespace gui {

namespace {
constexpr uint32_t kPaper = 0xFFFFFFFFu, kInk = 0xFF000000u, kHeadingInk = 0xFF000080u, kLinkInk = 0xFF0000EEu, kHoverInk = 0xFFCC0000u;
constexpr uint32_t kCodeShade = 0xFFEAEAEAu, kCodeShadeDark = 0xFF303030u, kRuleInk = 0xFF808080u;
constexpr uint32_t kInkDark = 0xFFE8E8E8u, kLinkInkDark = 0xFF8AB4FFu, kHeadingInkDark = 0xFFB0B0FFu;
constexpr uint32_t kFoundMark = 0x70FFC800u;      // over the words that were looked for
constexpr uint8_t kPageUp = 0x4B, kPageDown = 0x4E, kHome = 0x4A, kEnd = 0x4D, kSpace = hardware::key::kSpace, kUp = hardware::key::kUp, kDown = hardware::key::kDown;

// Is the colour dark enough that text on it should be light?
bool is_dark(uint32_t color) {
  const uint32_t r = (color >> 16) & 0xFF, g = (color >> 8) & 0xFF, b = color & 0xFF;
  return (r * 299 + g * 587 + b * 114) / 1000 < 128;
}
}  // namespace

PageView::PageView(allocators::IAllocator& allocator)
    : Control(allocator), layout_(allocator), scroll_bar_(allocator, Orientation::Vertical), across_bar_(allocator, Orientation::Horizontal), clicked_link_(allocator), hovered_link_(allocator), hovered_base_(allocator),
      raster_(allocator), text_(allocator), find_words_(allocator), fallback_(allocator), found_(allocator), areas_(allocator), area_requests_(allocator) {
  scroll_bar_.on_value_changed(Handler::immediate(&PageView::scroll_changed, this));
  across_bar_.on_value_changed(Handler::immediate(&PageView::scroll_changed, this));
  across_bar_.set_step(40);
  across_bar_.set_visible(false);
  add(&scroll_bar_);
  add(&across_bar_);
  static uint64_t next_layer_key = 0;
  layer_key_ = __atomic_add_fetch(&next_layer_key, 1, __ATOMIC_RELAXED);   // (a layer of the renderer per view: never one an earlier view used)
}

void PageView::invalidate_objects(ArrayView<const uint32_t> nodes) {
  UiGuard lock(this);
  for (const uint32_t node : nodes) {
    bool known = false;
    for (uint32_t i = 0; i < changed_object_count_ && !known; ++i) known = changed_objects_[i] == node;
    if (known) continue;
    if (changed_object_count_ == kMaxChangedObjects) {   // (too many to track one by one: the page is drawn again)
      ++content_version_;
      changed_object_count_ = 0;
      break;
    }
    changed_objects_[changed_object_count_++] = node;
  }
  invalidate();
}

PageView::~PageView() { raster_.stop(); }

void PageView::raster_ready(void* self) { static_cast<PageView*>(self)->invalidate(); }   // (on the drawing thread: invalidate only flags the window)

void PageView::set_picture(UniquePointer<browser::PagePicture> picture, bool keep_scroll) {
  UiGuard lock(this);
  const int64_t old_width = picture_ ? picture_->width() : 0, old_height = picture_ ? picture_->height() : 0;
  const uint32_t old_zoom = picture_zoom();
  String before(allocator());
  const bool had_selection = has_selection(), had_text = keep_scroll && had_selection && before.assign(text_.text());
  picture_ = SharedPointer<browser::PagePicture>::from(util::move(picture));
  text_.clear();
  text_made_ = false;
  // (in another size, the same part of the page stays on show)
  if (keep_scroll && picture_ && picture_->zoom != old_zoom) {
    if (old_width > 0) scroll_.x = static_cast<int32_t>(int64_t{scroll_.x} * picture_->width() / old_width);
    if (old_height > 0) scroll_.y = static_cast<int32_t>(int64_t{scroll_.y} * picture_->height() / old_height);
  }
  ++content_version_;
  changed_object_count_ = 0;
  document_ = UniquePointer<browser::HtmlDocument>();
  picture_mode_ = true;
  if (!fonts_) {
    fonts_ = UniquePointer<font::FontSet>::make(allocator(), allocator());
    if (fonts_) fonts_->add_bundled_fonts();
  }
  if (fonts_ && picture_) fonts_->use_web_fonts(picture_->fonts);   // (without the memory for them the text is drawn in the system's fonts)
  if (!keep_scroll) scroll_ = paint::ScrollOffset(), wide_flips_ = 0, key_area_ = 0, area_requests_.clear();
  areas_.clear();
  if (picture_) {
    for (paint::ScrollArea a : picture_->scroll_areas.view()) {
      for (const AreaRequest& r : area_requests_)      // (it is on its way further already)
        if (r.node == a.node) a.x = r.x, a.y = r.y;
      areas_.push_back(a);
    }
  }
  hover_ = -1;
  hovered_link_node_ = 0;
  hovered_link_.clear();
  hovered_base_.clear();
  // (the same page drawn again - the press itself changed how it looks, as :active does - keeps the press: its node serials still mean the same, and the click is
  // decided when the button comes up)
  if (!keep_scroll) press_link_ = -1, press_node_ = 0, pressed_text_ = selecting_ = false;
  // What is selected stays selected while the page says the same.
  if (had_selection && !(had_text && page_text() && text_.text() == before)) {
    anchor_ = caret_ = 0;
    pressed_text_ = selecting_ = false;
    fire(selection_handler_);
  }
  search_page();
  settle_bars();
  measure();
  sync_scroll_bar();
  invalidate();
}

void PageView::set_zoom(uint32_t percent) {
  UiGuard lock(this);
  percent = percent < kMinZoom ? kMinZoom : percent > kMaxZoom ? kMaxZoom : percent;
  if (percent == zoom_) return;
  zoom_ = percent;
  if (picture_mode_) fire(resize_handler_);
}

uint32_t PageView::next_zoom(uint32_t percent, bool larger) {
  static constexpr uint32_t kSizes[] = {50, 67, 75, 80, 90, 100, 110, 125, 150, 175, 200, 250, 300};
  static_assert(kSizes[0] == kMinZoom && kSizes[sizeof(kSizes) / sizeof(kSizes[0]) - 1] == kMaxZoom);
  uint32_t smaller = kMinZoom;
  for (const uint32_t size : kSizes) {
    if (larger && size > percent) return size;
    if (size < percent) smaller = size;
  }
  return larger ? kMaxZoom : smaller;
}

paint::ScrollOffset PageView::furthest() const {
  const int32_t width = picture_ ? picture_->width() : 0, height = picture_ ? picture_->height() : 0;
  return {wide_ && width > viewport_w_ ? width - viewport_w_ : 0, height > viewport_h_ ? height - viewport_h_ : 0};
}

void PageView::scroll_to_pixel(paint::ScrollOffset to) {
  UiGuard lock(this);
  const paint::ScrollOffset before = scroll_, most = furthest();
  const int32_t least = leftmost();
  scroll_ = {to.x < least ? least : to.x > most.x ? most.x : to.x, to.y < 0 ? 0 : to.y > most.y ? most.y : to.y};
  sync_scroll_bar();
  invalidate();
  if (scroll_ != before) fire(scroll_handler_);
}

void PageView::settle_bars() {
  constexpr uint8_t kMostFlips = 4;
  // (wider than what it was laid out for: after the view got another size the page that fits it is on its way)
  const int64_t fits = !picture_ ? 0 : picture_->viewport_width > 0 ? int64_t{picture_->viewport_width} * picture_->zoom / 100 + 1 : int64_t{bounds_.width} - ScrollBar::kThickness;
  const bool wide = picture_mode_ && picture_ && picture_->width() - picture_->left() > fits && static_cast<int32_t>(bounds_.height) > 3 * ScrollBar::kThickness;
  if (wide == wide_ || (!wide && picture_mode_ && wide_flips_ >= kMostFlips)) return;
  wide_ = wide;
  wide_flips_ += wide_flips_ < kMostFlips;
  across_bar_.set_visible(wide);
  layout();   // (which says how large the page can be now)
}

bool PageView::hit(int32_t x, int32_t y, paint::HitResult* result) const {
  if (!picture_ || x < 0 || x >= viewport_w_ || y < 0 || y >= viewport_h_) return false;
  return picture_->hit(x + scroll_.x, y + scroll_.y, scroll_, result);
}

void PageView::set_hover_node(uint32_t link_node) {
  if (link_node == hovered_link_node_) return;
  hovered_link_node_ = link_node;
  hovered_link_.clear();
  hovered_base_.clear();
  if (link_node && picture_) {
    const dom::Node* n = picture_->node(link_node);
    const browser::PagePicture::Frame* frame = picture_->frame_of(link_node);
    StringView href;
    if (n && dom::get_attribute(n, "href", &href)) hovered_link_.assign(href);
    if (frame) hovered_base_.assign(frame->address.view());
  }
  fire(hover_handler_);
  invalidate();
}

void PageView::set_document(UniquePointer<browser::HtmlDocument> document, bool keep_scroll) {
  UiGuard lock(this);
  document_ = util::move(document);
  stale_ = true;
  if (!keep_scroll) top_ = 0;
  hover_ = press_link_ = -1;
  press_node_ = 0;
  hovered_link_.clear();
  settle_bars();
  measure();
  sync_scroll_bar();
  invalidate();
}

void PageView::measure() {
  {
    const int32_t w = static_cast<int32_t>(bounds_.width) - ScrollBar::kThickness, h = static_cast<int32_t>(bounds_.height) - (wide_ ? ScrollBar::kThickness : 0);
    viewport_w_ = w > 1 ? w : 1;
    viewport_h_ = h > 1 ? h : 1;
  }
  if (picture_mode_) {
    const paint::ScrollOffset most = furthest();
    const int32_t least = leftmost();
    scroll_ = {scroll_.x > most.x ? most.x : scroll_.x < least ? least : scroll_.x, scroll_.y > most.y ? most.y : scroll_.y};
    return;
  }
  const int32_t w = static_cast<int32_t>(bounds_.width) - ScrollBar::kThickness - 2 * kMargin, h = static_cast<int32_t>(bounds_.height);
  const uint32_t columns = w >= Painter::kGlyphWidth ? static_cast<uint32_t>(w / Painter::kGlyphWidth) : 1;
  rows_ = h >= kLineHeight ? static_cast<uint32_t>(h / kLineHeight) : 1;
  if (stale_ || columns != layout_.columns()) {
    if (document_) layout_.build(*document_, columns);
    else layout_.clear();
    stale_ = false;
  }
  const uint32_t lines = layout_.line_count();
  if (top_ + rows_ > lines) top_ = lines > rows_ ? lines - rows_ : 0;
}

void PageView::sync_scroll_bar() {
  syncing_ = true;
  if (picture_mode_) {
    scroll_bar_.set_step(40);
    scroll_bar_.set_metrics(picture_ ? picture_->height() : 0, viewport_h_);
    scroll_bar_.set_value(scroll_.y);
    across_bar_.set_metrics(picture_ ? furthest().x - leftmost() + viewport_w_ : 0, viewport_w_);
    across_bar_.set_value(scroll_.x - leftmost());
    syncing_ = false;
    return;
  }
  scroll_bar_.set_metrics(static_cast<int32_t>(layout_.line_count()), static_cast<int32_t>(rows_));
  scroll_bar_.set_value(static_cast<int32_t>(top_));
  syncing_ = false;
}

void PageView::layout() {
  if (bounds_.width != settled_w_ || bounds_.height != settled_h_) {
    settled_w_ = bounds_.width;
    settled_h_ = bounds_.height;
    wide_flips_ = 0;
  }
  measure();
  sync_scroll_bar();
  if (picture_mode_) {
    if (viewport_w_ != notified_w_ || viewport_h_ != notified_h_) {
      notified_w_ = viewport_w_;
      notified_h_ = viewport_h_;
      fire(resize_handler_);
    }
  } else if (layout_.columns() != notified_columns_ || rows_ != notified_rows_) {
    notified_columns_ = layout_.columns();
    notified_rows_ = rows_;
    fire(resize_handler_);
  }
  const int32_t thick = ScrollBar::kThickness;
  const int32_t below = wide_ ? thick : 0, w = static_cast<int32_t>(bounds_.width), h = static_cast<int32_t>(bounds_.height);
  scroll_bar_.set_bounds({w - thick, 0, static_cast<uint32_t>(thick), static_cast<uint32_t>(h > below ? h - below : 0)});
  across_bar_.set_bounds({0, h - below, static_cast<uint32_t>(w > thick ? w - thick : 0), static_cast<uint32_t>(below)});
  Control::layout();
}

void PageView::scroll_changed(void* self, Control&) {
  auto* v = static_cast<PageView*>(self);
  if (v->syncing_) return;
  if (v->picture_mode_) {
    const paint::ScrollOffset before = v->scroll_;
    v->scroll_ = {v->across_bar_.value() + v->leftmost(), v->scroll_bar_.value()};
    v->invalidate();
    if (v->scroll_ != before) v->fire(v->scroll_handler_);
    return;
  }
  v->top_ = static_cast<uint32_t>(v->scroll_bar_.value());
  v->invalidate();
}

void PageView::scroll_to_line(uint32_t line) {
  if (picture_mode_) {
    scroll_to_row(static_cast<int32_t>(line) * kLineHeight);
    return;
  }
  UiGuard lock(this);
  const uint32_t lines = layout_.line_count();
  const uint32_t max_top = lines > rows_ ? lines - rows_ : 0;
  top_ = line < max_top ? line : max_top;
  sync_scroll_bar();
  invalidate();
}

void PageView::scroll_by(int32_t lines) {
  if (picture_mode_) {
    scroll_by_y(lines * kLineHeight);
    return;
  }
  UiGuard lock(this);
  int64_t to = static_cast<int64_t>(top_) + lines;
  if (to < 0) to = 0;
  scroll_to_line(static_cast<uint32_t>(to));
}

// --- Links ------------------------------------------------------------------------------------------

bool PageView::locate(int32_t x, int32_t y, uint32_t* line, uint32_t* column) const {
  const int32_t usable = static_cast<int32_t>(bounds_.width) - ScrollBar::kThickness;
  if (x < kMargin || x >= usable || y < 0) return false;
  const uint32_t l = top_ + static_cast<uint32_t>(y / kLineHeight);
  if (l >= layout_.line_count()) return false;
  *line = l;
  *column = static_cast<uint32_t>((x - kMargin) / Painter::kGlyphWidth);
  return true;
}

int32_t PageView::link_index_at(int32_t x, int32_t y) const {
  if (picture_mode_) {
    paint::HitResult r;
    return hit(x, y, &r) && r.link ? static_cast<int32_t>(r.link) : -1;
  }
  uint32_t line, column;
  if (!document_ || !locate(x, y, &line, &column)) return -1;
  return layout_.link_at(*document_, line, column);
}

uint32_t PageView::node_at(int32_t x, int32_t y) const {
  if (picture_mode_) {
    paint::HitResult r;
    return hit(x, y, &r) ? r.node : 0;
  }
  uint32_t line, column;
  if (!document_ || !locate(x, y, &line, &column)) return 0;
  const int64_t piece = layout_.piece_at(line, column);
  return piece < 0 ? 0 : document_->run(layout_.piece(static_cast<uint32_t>(piece)).run).node;
}

bool PageView::object_at(int32_t x, int32_t y, uint32_t* piece_index, int32_t* ox, int32_t* oy) const {
  uint32_t line, column;
  if (!document_ || !locate(x, y, &line, &column)) return false;
  const int64_t p = layout_.piece_at(line, column);
  if (p < 0) return false;
  const browser::Piece& piece = layout_.piece(static_cast<uint32_t>(p));
  if (document_->run(piece.run).object == 0) return false;
  *piece_index = static_cast<uint32_t>(p);
  *ox = kMargin + static_cast<int32_t>(piece.column) * Painter::kGlyphWidth;
  *oy = (static_cast<int32_t>(line) - static_cast<int32_t>(piece.from) - static_cast<int32_t>(top_)) * kLineHeight;
  return true;
}

bool PageView::link_at(int32_t x, int32_t y, String* target) const {
  UiGuard lock(this);
  const int32_t link = link_index_at(x, y);
  if (link < 0) return false;
  return target->assign(document_->link(static_cast<uint32_t>(link)));
}

void PageView::set_hover(int32_t link) {
  if (link == hover_) return;
  hover_ = link;
  hovered_link_.assign(link >= 0 && document_ ? document_->link(static_cast<uint32_t>(link)) : StringView());
  invalidate();
  fire(hover_handler_);
}

void PageView::set_pointer(uint32_t node, bool pressed) {
  if (node == pointer_node_ && pressed == pointer_pressed_) return;
  pointer_node_ = node;
  pointer_pressed_ = pressed;
  if (pointer_handler_.function) fire(pointer_handler_);
}

void PageView::note_mouse(MouseInput::Kind kind, const MouseArgs& args) {
  if (!mouse_handler_.function) return;
  using Kind = MouseInput::Kind;
  MouseInput m;
  m.kind = kind;
  m.button = args.button;
  if (kind == Kind::Down || kind == Kind::Up) {
    bool& held = args.button == MouseButton::Right ? right_ : args.button == MouseButton::Middle ? middle_ : left_;
    held = kind == Kind::Down;
  }
  if (kind == Kind::Down) {
    const uint64_t now = clock_ ? __atomic_load_n(clock_, __ATOMIC_ACQUIRE) : 0;
    const bool again = clock_ && down_clicks_ && now - down_time_ < 500 && args.x - down_x_ < 5 && down_x_ - args.x < 5 && args.y - down_y_ < 5 && down_y_ - args.y < 5;
    down_clicks_ = again ? static_cast<uint8_t>(down_clicks_ < 255 ? down_clicks_ + 1 : 255) : uint8_t{1};
    down_time_ = now;
    down_x_ = args.x, down_y_ = args.y;
  }
  m.left = left_, m.right = right_, m.middle = middle_;
  m.clicks = down_clicks_ ? down_clicks_ : uint8_t{1};
  if (Window* w = window()) m.modifiers = w->held_modifiers();
  if (kind != Kind::Leave) {
    const uint32_t zoom = picture_zoom();
    m.node = node_at(args.x, args.y);
    m.x = picture_mode_ ? to_css(args.x + scroll_.x, zoom) : args.x - kMargin;
    m.y = picture_mode_ ? to_css(args.y + scroll_.y, zoom) : args.y + static_cast<int32_t>(top_) * kLineHeight;
  }
  if (kind == Kind::Wheel) m.wheel = args.wheel, m.wheel_x = args.wheel_x, m.waits = wheel_interest_ == 2, m.view_x = args.x, m.view_y = args.y;
  MouseInput* last = mouse_count_ ? &mouse_queue_[(mouse_first_ + mouse_count_ - 1) % kMouseQueue] : nullptr;
  if (last && kind == Kind::Move && last->kind == Kind::Move) {
    *last = m;
    return;
  }
  if (mouse_count_ == kMouseQueue) {
    // (the page does not answer: a press or a move is let go, but a release always arrives, in the place of what came last)
    if (kind != Kind::Up) return;
    *last = m;
    return;
  }
  mouse_queue_[(mouse_first_ + mouse_count_++) % kMouseQueue] = m;
  fire(mouse_handler_);
}

bool PageView::take_mouse(MouseInput* out) {
  UiGuard lock(this);
  if (mouse_count_ == 0) return false;
  *out = mouse_queue_[mouse_first_];
  mouse_first_ = (mouse_first_ + 1) % kMouseQueue;
  --mouse_count_;
  return true;
}

// --- Boxes on the page that scroll ---------------------------------------------------------------------------------------------------

paint::ScrollArea* PageView::area_of(uint32_t node) {
  for (paint::ScrollArea& a : areas_)
    if (a.node == node && node != 0) return &a;
  return nullptr;
}

bool PageView::is_in_area(uint32_t node, uint32_t area) const {
  return picture_ && picture_->inside(node, area);
}

paint::ScrollArea* PageView::area_at(int32_t x, int32_t y, bool bar, bool* vertical) {
  if (!picture_mode_ || areas_.count() == 0) return nullptr;
  const uint32_t under = node_at(x, y);
  for (uint64_t i = areas_.count(); i > 0; --i) {   // (the inner ones come last)
    paint::ScrollArea& a = areas_[i - 1];
    const int32_t at_x = x + origin_of(a).x, at_y = y + origin_of(a).y;
    if (!a.visible.contains(at_x, at_y) || !(a.has_bar_x() || a.has_bar_y())) continue;
    if (under != 0 && !is_in_area(under, a.node)) continue;   // (something else lies over it)
    if (!bar) return &a;
    static constexpr bool kBothWays[] = {true, false};
    for (const bool down : kBothWays) {
      if (!(down ? a.has_bar_y() : a.has_bar_x()) || !a.track(down, area_bar()).contains(at_x, at_y)) continue;
      *vertical = down;
      return &a;
    }
    return nullptr;
  }
  return nullptr;
}

bool PageView::move_area(paint::ScrollArea* area, int32_t x, int32_t y) {
  x = x < area->min_x ? area->min_x : x > area->max_x ? area->max_x : x;
  y = y < 0 ? 0 : y > area->max_y ? area->max_y : y;
  if (x == area->x && y == area->y) return false;
  area->x = x;
  area->y = y;
  bool queued = false;
  for (AreaRequest& r : area_requests_)
    if (r.node == area->node) r.x = x, r.y = y, queued = true;
  if (!queued && !area_requests_.push_back({area->node, x, y})) [[unlikely]] return false;
  fire(area_handler_);
  return true;
}

bool PageView::take_area_scroll(uint32_t* node, int32_t* x, int32_t* y) {
  UiGuard lock(this);
  if (area_requests_.count() == 0) return false;
  const AreaRequest r = area_requests_[0];
  area_requests_.remove_at(0);
  *node = r.node;
  const uint32_t zoom = picture_zoom();
  // (the end of the box stays its end, whatever the rounding)
  const paint::ScrollArea* a = area_of(r.node);
  *x = to_css(r.x, zoom) + (zoom == 100 || !a || r.x == 0 ? 0 : r.x == a->max_x ? 1 : r.x == a->min_x ? -1 : 0);
  *y = to_css(r.y, zoom) + (a && r.y == a->max_y && zoom != 100);
  return true;
}

// The innermost box at a place that can go that way goes; false if there is none.
bool PageView::scroll_area_by(int32_t x, int32_t y, int32_t across, int32_t down) {
  const paint::ScrollArea* inner = area_at(x, y, false, nullptr);
  if (!inner) return false;
  const uint32_t from = inner->node;
  for (uint64_t i = areas_.count(); i > 0; --i) {
    paint::ScrollArea& a = areas_[i - 1];
    if (a.node != from && !is_in_area(from, a.node)) continue;
    const bool moves_x = a.has_bar_x() && (across < 0 ? a.x > a.min_x : across > 0 && a.x < a.max_x), moves_y = a.has_bar_y() && (down < 0 ? a.y > 0 : down > 0 && a.y < a.max_y);
    if (moves_x || moves_y) return move_area(&a, a.x + (moves_x ? across : 0), a.y + (moves_y ? down : 0));
  }
  return false;
}

void PageView::wheel_scroll(int32_t x, int32_t y, int32_t wheel, int32_t wheel_x) {
  UiGuard lock(this);
  const int32_t lines = wheel > 0 ? -3 : wheel < 0 ? 3 : 0, across = wheel_x > 0 ? 3 * kLineHeight : wheel_x < 0 ? -3 * kLineHeight : 0;
  if (lines != 0 && !scroll_area_by(x, y, 0, lines * kLineHeight)) scroll_by(lines);
  if (across != 0 && picture_mode_ && !scroll_area_by(x, y, across, 0)) scroll_by_x(across);
}

void PageView::turn_wheel(const MouseArgs& args) {
  UiGuard lock(this);
  if ((args.wheel != 0 || args.wheel_x != 0) && wheel_interest_ != 0 && mouse_handler_.function && mouse_count_ < kMouseQueue) {   // (a page that does not answer does not keep the wheel)
    note_mouse(MouseInput::Kind::Wheel, args);
    if (wheel_interest_ == 2) return;
  }
  wheel_scroll(args.x, args.y, args.wheel, args.wheel_x);
}

void PageView::on_mouse_wheel(const MouseArgs& args) { turn_wheel(args); }
void PageView::on_mouse_wheel_x(const MouseArgs& args) { turn_wheel(args); }

bool PageView::press_area_bar(int32_t x, int32_t y) {
  bool vertical = true;
  paint::ScrollArea* a = area_at(x, y, true, &vertical);
  if (!a) return false;
  const paint::IRect thumb = a->thumb(vertical, area_bar());
  const int32_t at = vertical ? y + origin_of(*a).y : x + origin_of(*a).x, start = vertical ? thumb.y : thumb.x, end = vertical ? thumb.bottom() : thumb.right();
  key_area_ = a->node;
  if (at >= start && at < end) {
    drag_area_ = a->node;
    drag_vertical_ = vertical;
    drag_grab_ = at - start;
    return true;
  }
  const int32_t screen = (vertical ? a->view.height : a->view.width) * 9 / 10, by = at < start ? -screen : screen;
  move_area(a, a->x + (vertical ? 0 : by), a->y + (vertical ? by : 0));
  return true;
}

void PageView::drag_area_bar(int32_t x, int32_t y) {
  paint::ScrollArea* a = area_of(drag_area_);
  if (!a) {   // (the page changed: it does not scroll any more)
    drag_area_ = 0;
    return;
  }
  const int32_t to = a->offset_for_thumb(drag_vertical_, area_bar(), (drag_vertical_ ? y + origin_of(*a).y : x + origin_of(*a).x) - drag_grab_);
  move_area(a, drag_vertical_ ? a->x : to, drag_vertical_ ? to : a->y);
}

// The keys that scroll, for the box that was clicked last; on a page that has nothing to scroll itself, for its largest box that does. At its end the page goes on.
bool PageView::area_key(const KeyArgs& args) {
  UiGuard lock(this);
  paint::ScrollArea* a = area_of(key_area_);
  if (!a && picture_ && picture_->height() <= viewport_h_) {
    int64_t most = 0;
    for (paint::ScrollArea& each : areas_) {
      const int64_t size = int64_t{each.visible.width} * each.visible.height;
      if (each.has_bar_y() && size > most) a = &each, most = size;
    }
  }
  if (!a) return false;
  const int32_t step = 40, screen = a->view.height > 80 ? a->view.height - 40 : a->view.height;
  const bool shift = args.modifiers & hardware::modifier::kShift;
  switch (args.usage) {
    case kUp: return a->has_bar_y() && move_area(a, a->x, a->y - step);
    case kDown: return a->has_bar_y() && move_area(a, a->x, a->y + step);
    case hardware::key::kLeft: return a->has_bar_x() && move_area(a, a->x - step, a->y);
    case hardware::key::kRight: return a->has_bar_x() && move_area(a, a->x + step, a->y);
    case kPageUp: return a->has_bar_y() && move_area(a, a->x, a->y - screen);
    case kPageDown: return a->has_bar_y() && move_area(a, a->x, a->y + screen);
    case kSpace: return a->has_bar_y() && move_area(a, a->x, a->y + (shift ? -screen : screen));
    case kHome: return a->has_bar_y() && move_area(a, a->x, 0);
    case kEnd: return a->has_bar_y() && move_area(a, a->x, a->max_y);
    default: return false;
  }
}

void PageView::drop_press() {
  UiGuard lock(this);
  if (!pressed_text_) return;
  pressed_text_ = selecting_ = false;
  clear_selection();
}

void PageView::on_mouse_down(const MouseArgs& args) {
  UiGuard lock(this);
  if (args.button == MouseButton::Left && press_area_bar(args.x, args.y)) return;
  if (const paint::ScrollArea* area = area_at(args.x, args.y, false, nullptr)) key_area_ = area->node;
  else key_area_ = 0;
  note_mouse(MouseInput::Kind::Down, args);
  if (args.button == MouseButton::Left) set_pointer(pointer_node_ ? pointer_node_ : node_at(args.x, args.y), true);
  press_link_ = args.button == MouseButton::Left ? link_index_at(args.x, args.y) : -1;
  press_node_ = args.button == MouseButton::Left && node_handler_.function ? node_at(args.x, args.y) : 0;
  if (args.button != MouseButton::Left || !picture_mode_) return;
  pressed_text_ = selecting_ = false;
  const uint64_t now = clock_ ? __atomic_load_n(clock_, __ATOMIC_ACQUIRE) : 0;
  const bool twice = clock_ && press_time_ && now - press_time_ < 500 && args.x - press_x_ < 5 && press_x_ - args.x < 5 && args.y - press_y_ < 5 && press_y_ - args.y < 5;
  press_x_ = args.x, press_y_ = args.y;
  press_time_ = twice ? 0 : now;
  uint32_t at = 0;
  if (selects_at(args.x, args.y) && text_position(args.x, args.y, &at)) {
    paint::HitResult under;
    if (twice && hit(args.x, args.y, &under) && under.text) {      // (the second press of a double click: the word)
      const TextRange word = text_.word_at(at);
      select(word.from, word.to);
      selecting_ = true;
      return;
    }
    select(at, at);
    pressed_text_ = true;
  } else {
    clear_selection();
  }
}

void PageView::on_mouse_move(const MouseArgs& args) {
  UiGuard lock(this);
  if (drag_area_ != 0) {
    drag_area_bar(args.x, args.y);
    return;
  }
  note_mouse(MouseInput::Kind::Move, args);
  if (picture_mode_) {
    paint::HitResult r;
    if (pressed_text_) drag_selection(args.x, args.y);
    const bool found = hit(args.x, args.y, &r);
    set_hover_node(found ? r.link : 0);
    set_pointer(found ? r.node : 0, pointer_pressed_);
    return;
  }
  set_hover(link_index_at(args.x, args.y));
  set_pointer(node_at(args.x, args.y), pointer_pressed_);
}

void PageView::on_mouse_up(const MouseArgs& args) {
  UiGuard lock(this);
  if (drag_area_ != 0) {
    if (args.button == MouseButton::Left) drag_area_ = 0;
    return;
  }
  note_mouse(MouseInput::Kind::Up, args);
  const int32_t pressed = press_link_;
  const uint32_t pressed_node = press_node_;
  set_pointer(pointer_node_, false);
  press_link_ = -1;
  press_node_ = 0;
  const bool selected = selecting_ && pressed_text_;
  pressed_text_ = selecting_ = false;
  if (selected && args.button == MouseButton::Left) return;      // (the end of a selection is not a click)
  if (pressed_node != 0 && args.button == MouseButton::Left && node_at(args.x, args.y) == pressed_node) {
    clicked_node_ = pressed_node;
    const uint32_t zoom = picture_zoom();
    clicked_x_ = picture_mode_ ? to_css(args.x + scroll_.x, zoom) : args.x - kMargin;
    clicked_y_ = picture_mode_ ? to_css(args.y + scroll_.y, zoom) : args.y + static_cast<int32_t>(top_) * kLineHeight;
    clicked_object_ = 0;
    uint32_t piece_index;
    int32_t ox, oy;
    paint::HitResult found;
    if (picture_mode_) {
      if (hit(args.x, args.y, &found) && found.object) {
        clicked_object_ = 1;
        clicked_local_x_ = to_css(found.local_x, zoom);
        clicked_local_y_ = to_css(found.local_y, zoom);
        clicked_w_ = static_cast<uint32_t>(to_css(found.rect.width, zoom));
        clicked_h_ = static_cast<uint32_t>(to_css(found.rect.height, zoom));
      }
    } else if (object_at(args.x, args.y, &piece_index, &ox, &oy)) {
      const browser::Piece& piece = layout_.piece(piece_index);
      clicked_object_ = document_->run(piece.run).object;
      clicked_local_x_ = args.x - ox;
      clicked_local_y_ = args.y - oy;
      clicked_w_ = piece.px_w;
      clicked_h_ = piece.px_h;
    }
    fire(node_handler_);
    return;
  }
  if (pressed < 0 || args.button != MouseButton::Left || link_index_at(args.x, args.y) != pressed || !document_) return;
  clicked_link_.assign(document_->link(static_cast<uint32_t>(pressed)));
  fire(link_handler_);
}

void PageView::on_mouse_leave() {
  UiGuard lock(this);
  note_mouse(MouseInput::Kind::Leave, MouseArgs());
  if (picture_mode_) set_hover_node(0);
  set_hover(-1);
  set_pointer(0, false);
}

CursorShape PageView::cursor_shape(int32_t x, int32_t y) const {
  if (!picture_mode_) return CursorShape::Arrow;
  if (pressed_text_ && selecting_) return CursorShape::IBeam;
  paint::HitResult r;
  if (!hit(x, y, &r)) return CursorShape::Arrow;
  if (r.link) return CursorShape::Hand;
  const dom::Node* field = r.rect.width > 0 && picture_ ? picture_->node(r.node) : nullptr;
  if (field && r.cursor != static_cast<uint8_t>(browser::Cursor::Default) && (field->is_tag("textarea") || (field->is_tag("input") && dom::is_text_field(dom::input_type(field))))) return CursorShape::IBeam;   // (a click puts the caret there)
  return r.text && selects_at(x, y) ? CursorShape::IBeam : CursorShape::Arrow;
}

// --- Text: selecting and finding -----------------------------------------------------------------------------------------------

PageText* PageView::page_text() {
  if (!picture_mode_ || !picture_ || !fonts_) return nullptr;
  if (!text_made_) text_made_ = text_.build(picture_->list);
  text_.set_window(scroll_);
  return text_made_ && text_.size() ? &text_ : nullptr;
}

void PageView::select(uint32_t anchor, uint32_t caret) {
  const bool same = (anchor == caret && anchor_ == caret_) || (anchor == anchor_ && caret == caret_);
  anchor_ = anchor, caret_ = caret;
  if (same) return;
  invalidate();
  fire(selection_handler_);
}

void PageView::clear_selection() {
  UiGuard lock(this);
  select(caret_, caret_);
}

void PageView::select_all() {
  UiGuard lock(this);
  if (page_text()) select(0, text_.size());
}

bool PageView::selected_text(String* out) const {
  UiGuard lock(this);
  out->clear();
  const TextRange s = selection();
  return !has_selection() || out->assign(text_.text().substr(s.from, s.to - s.from));
}

bool PageView::copy_selection() {
  String text(allocator());
  return selected_text(&text) && clipboard_put_text(window() ? window()->clipboard() : nullptr, &fallback_, text);
}

bool PageView::text_position(int32_t x, int32_t y, uint32_t* position) {
  return page_text() && text_.position_at(picture_->list, *fonts_, x + scroll_.x, y + scroll_.y, position);
}

// Anywhere but on a picture or something that is worked with the mouse or typed in.
bool PageView::selects_at(int32_t x, int32_t y) const {
  if (!picture_ || x < 0 || x >= viewport_w_) return false;
  paint::HitResult r;
  if (!hit(x, y, &r)) return true;
  if (r.object) return false;
  const dom::Node* n = picture_->node(r.node);
  for (; n; n = n->parent)
    if (n->is_tag("button") || n->is_tag("input") || n->is_tag("textarea") || n->is_tag("select")) return false;
  return true;
}

void PageView::drag_selection(int32_t x, int32_t y) {
  constexpr int32_t kSlack = 4;      // (a hand that shakes during a click selects nothing)
  if (!selecting_ && x - press_x_ < kSlack && press_x_ - x < kSlack && y - press_y_ < kSlack && press_y_ - y < kSlack) return;
  selecting_ = true;
  if (y < 0) scroll_by_y(y < -40 ? -40 : y);
  else if (y >= viewport_h_) scroll_by_y(y - viewport_h_ > 39 ? 40 : y - viewport_h_ + 1);
  if (x < 0) scroll_by_x(x < -40 ? -40 : x);
  else if (x >= viewport_w_) scroll_by_x(x - viewport_w_ > 39 ? 40 : x - viewport_w_ + 1);
  uint32_t at = 0;
  if (text_position(x, y, &at)) select(anchor_, at);
}

bool PageView::selection_key(const KeyArgs& args) {
  namespace key = hardware::key;
  constexpr uint8_t kInsert = 0x49;
  const bool control = args.modifiers & hardware::modifier::kControl, shift = args.modifiers & hardware::modifier::kShift;
  if (!picture_mode_ || (args.modifiers & (hardware::modifier::kLeftAlt | hardware::modifier::kRightAlt))) return false;
  if (control && !shift) {
    if (args.usage == key::kA) return select_all(), true;
    if (args.usage == key::kA + 2 || args.usage == kInsert) return has_selection() && (static_cast<void>(copy_selection()), true);
    return false;
  }
  if (!shift || (args.usage != key::kLeft && args.usage != key::kRight && args.usage != kUp && args.usage != kDown && args.usage != kHome && args.usage != kEnd) || !page_text()) return false;
  if (!has_selection()) {      // (from the first text on show)
    uint32_t top = 0;
    if (!text_position(0, 0, &top)) return false;
    anchor_ = caret_ = top;
  }
  uint32_t to = caret_;
  if (args.usage == key::kLeft || args.usage == key::kRight) {
    to = text_.step(caret_, (args.usage == key::kRight) != text_.runs_left(picture_->list, caret_), control);
  } else if (control) {      // (Ctrl+Shift+Home and End: the ends of the page)
    if (args.usage == kUp || args.usage == kDown) return false;
    to = args.usage == kHome ? 0 : text_.size();
  } else {
    // A row further, or an end of this one: where it is on the page, and what is there.
    const bool at_end = caret_ >= text_.size();
    const uint32_t from = at_end ? text_.step(caret_, false, false) : caret_;
    paint::IRect area;
    uint32_t place = from;
    while (place > 0 && !text_.area_of(picture_->list, *fonts_, {place, text_.step(place, true, false)}, &area)) place = text_.step(place, false, false);
    if (area.empty()) return true;
    const int32_t x = args.usage == kHome ? INT32_MIN / 2 : args.usage == kEnd ? INT32_MAX / 2 : at_end ? area.right() : area.x;
    int32_t y = area.y + area.height / 2;
    if (args.usage == kUp || args.usage == kDown) {
      const bool down = args.usage == kDown;
      for (uint32_t tries = 0; tries < 40 && to == caret_; ++tries) {
        y += down ? area.height / 2 + 1 : -(area.height / 2 + 1);
        if (y < 0 || y > picture_->height() || !text_.position_at(picture_->list, *fonts_, x, y, &to)) break;
        if (down ? to < caret_ : to > caret_) to = caret_;      // (beside it, not behind it)
      }
    } else if (!text_.position_at(picture_->list, *fonts_, x, y, &to)) {
      return true;
    }
  }
  select(anchor_, to);
  reveal(to < text_.size() ? TextRange{to, text_.step(to, true, false)} : TextRange{text_.step(to, false, false), to});
  return true;
}

void PageView::reveal(TextRange range) {
  paint::IRect area;
  if (!page_text() || !text_.area_of(picture_->list, *fonts_, range, &area)) return;
  measure();
  reveal_area(area);
}

void PageView::reveal_area(const paint::IRect& area) {
  paint::ScrollOffset to = scroll_;
  if (area.x < to.x || area.right() > to.x + viewport_w_) to.x = area.width > viewport_w_ ? area.x : area.x + area.width / 2 - viewport_w_ / 2;
  if (area.y < to.y || area.bottom() > to.y + viewport_h_) to.y = area.y + area.height / 2 - viewport_h_ / 2;
  if (to != scroll_) scroll_to_pixel(to);
}

void PageView::search_page() {
  const uint64_t before = found_at_;
  found_.clear();
  found_at_ = 0;
  if (find_words_.empty() || !page_text() || !text_.find(find_words_, &found_)) return;
  found_at_ = before < found_.count() ? before : 0;
  const TextRange s = selection();
  for (uint64_t i = 0; i < found_.count(); ++i)
    if (found_[i] == s) found_at_ = i;
}

void PageView::go_to_found(uint64_t index) {
  found_at_ = index;
  select(found_[index].from, found_[index].to);
  reveal(found_[index]);
  invalidate();
}

bool PageView::find(StringView words) {
  UiGuard lock(this);
  if (!find_words_.assign(words)) [[unlikely]] return false;
  search_page();
  invalidate();
  if (found_.empty()) {
    if (has_selection()) clear_selection();
    return false;
  }
  uint32_t from = selection().from;
  if (!has_selection() && !text_position(0, 0, &from)) from = 0;
  uint64_t i = 0;
  while (i < found_.count() && found_[i].from < from) ++i;
  go_to_found(i % found_.count());      // (round the end)
  return true;
}

bool PageView::find_next(bool forward) {
  UiGuard lock(this);
  const uint64_t count = found_.count();
  if (count == 0) return false;
  if (at_found()) return go_to_found((found_at_ + (forward ? 1 : count - 1)) % count), true;
  // From the selection, or from what is on show.
  uint32_t from = selection().from;
  if (!has_selection() && !text_position(0, 0, &from)) from = 0;
  uint64_t i = 0;
  while (i < count && found_[i].from < from) ++i;
  go_to_found(forward ? i % count : (i + count - 1) % count);
  return true;
}

void PageView::stop_finding() {
  UiGuard lock(this);
  find_words_.clear();
  found_.clear();
  found_at_ = 0;
  invalidate();
}

// What was found and what is selected, laid over the page.
void PageView::paint_marks(graphics::IRenderer2D& r, const Painter& painter, int32_t left, int32_t top, uint32_t paper) {
  if ((found_.empty() && !has_selection()) || !page_text()) return;
  const int32_t row = scroll_.y, end = scroll_.y + viewport_h_;
  const Rect2D view{left, top, static_cast<uint32_t>(viewport_w_), static_cast<uint32_t>(viewport_h_)};
  r.set_blend(graphics::BlendMode::Alpha);
  const auto mark = [&](TextRange range, uint32_t color) {
    text_.areas(picture_->list, *fonts_, range, row, end, [&](const paint::IRect& a) {
      const Rect2D shown = intersect({left + a.x - scroll_.x, top + a.y - row, static_cast<uint32_t>(a.width), static_cast<uint32_t>(a.height)}, view);
      if (shown.width && shown.height) r.fill_rect(shown, color);
    });
  };
  const TextRange s = selection();
  for (const TextRange& f : found_)
    if (!has_selection() || !(f == s)) mark(f, kFoundMark);
  // (over the letters, so that they can still be read: a light veil on a dark page)
  const uint32_t ink = is_dark(paper) ? painter.theme().selection_text : painter.theme().selection;
  if (has_selection()) mark(s, (ink & 0xFFFFFF) | 0x60000000u);
}

bool PageView::on_key(const KeyArgs& args) {
  {
    UiGuard lock(this);
    const bool held = args.modifiers & (hardware::modifier::kControl | hardware::modifier::kLeftAlt | hardware::modifier::kRightAlt);
    // (Control with A, C, V or X is the page's too: select all and the clipboard in a field)
    const bool edit_shortcut = (args.modifiers & hardware::modifier::kControl) && !(args.modifiers & (hardware::modifier::kLeftAlt | hardware::modifier::kRightAlt)) &&
                               (args.usage == hardware::key::kA || args.usage == hardware::key::kA + 2 || args.usage == hardware::key::kA + 21 || args.usage == hardware::key::kA + 23);
    // (F1, the menu key and such have no name for the page: they are commands of the window)
    const bool function_key = uint32_t{args.usage} - uint32_t{hardware::key::kF1} < 12 || args.usage == 0x65;
    // F4 and Alt+Up / Alt+Down open and close the list, the calendar or the clock of a field, and Alt+Shift with the arrows resizes a text area. (Alt+Left and Alt+Right are Back and Forward.)
    const bool control = args.modifiers & hardware::modifier::kControl, shift = args.modifiers & hardware::modifier::kShift;
    const bool field_key = !control && ((args.usage == hardware::key::kF1 + 3 && !held && !shift) || (held && (args.usage == kUp || args.usage == kDown)) ||
                                        (held && shift && (args.usage == hardware::key::kLeft || args.usage == hardware::key::kRight)));
    const bool wanted = capture_ == kCaptureAll ? (!held && !function_key) || edit_shortcut || field_key : capture_ == kCaptureHeard ? !held && !function_key : capture_ == kCaptureTab && args.usage == hardware::key::kTab;
    if (wanted && key_handler_.function && queued_ < 16) {
      queue_[queued_++] = args;
      fire(key_handler_);
      return true;
    }
  }
  return scroll_key(args);
}

bool PageView::take_key(KeyArgs* out) {
  UiGuard lock(this);
  if (queued_ == 0) return false;
  *out = queue_[0];
  for (uint8_t i = 1; i < queued_; ++i) queue_[i - 1] = queue_[i];
  --queued_;
  return true;
}

bool PageView::scroll_key(const KeyArgs& args) {
  if (args.modifiers & (hardware::modifier::kLeftAlt | hardware::modifier::kRightAlt)) return false;      // (a command of the window: Alt+Up, Alt+Home)
  {
    UiGuard lock(this);
    if (selection_key(args)) return true;
  }
  const bool shift = args.modifiers & hardware::modifier::kShift;
  if (picture_mode_) {
    if (area_key(args)) return true;
    const int32_t step = 40, screen = viewport_h_ > 80 ? viewport_h_ - 40 : viewport_h_;
    switch (args.usage) {
      case kUp: scroll_by_y(-step); return true;
      case kDown: scroll_by_y(step); return true;
      case hardware::key::kLeft: if (!wide_) return false; scroll_by_x(-step); return true;
      case hardware::key::kRight: if (!wide_) return false; scroll_by_x(step); return true;
      case kPageUp: scroll_by_y(-screen); return true;
      case kPageDown: scroll_by_y(screen); return true;
      case kSpace: scroll_by_y(shift ? -screen : screen); return true;
      case kHome: scroll_to_row(0); return true;
      case kEnd: scroll_to_row(picture_ ? picture_->height() : 0); return true;
      default: return false;
    }
  }
  const int32_t page = rows_ > 1 ? static_cast<int32_t>(rows_) - 1 : 1;
  switch (args.usage) {
    case kUp: scroll_by(-1); return true;
    case kDown: scroll_by(1); return true;
    case kPageUp: scroll_by(-page); return true;
    case kPageDown: scroll_by(page); return true;
    case kSpace: scroll_by(shift ? -page : page); return true;
    case kHome: scroll_to_line(0); return true;
    case kEnd: scroll_to_line(layout_.line_count()); return true;
    default: return false;
  }
}

// --- Painting ---------------------------------------------------------------------------------------

bool PageView::update_layer(graphics::IRenderer2D& r, const graphics::Rect2D& layer, int32_t left, int32_t top, uint32_t paper, bool full) {
  graphics::Rect2D area = layer;
  if (!full) {
    const bool any = changed_object_count_ != 0 &&
                     changed_objects_area(picture_->list, ArrayView<const uint32_t>(changed_objects_, changed_object_count_), left - scroll_.x, top - scroll_.y, scroll_, layer, &area);
    changed_object_count_ = 0;
    if (!any) return true;   // (nothing to draw again: the layer as it is)
  }
  bool fresh = false;
  if (!r.begin_retained(layer_key_, layer, area, &fresh)) return false;   // (the layer's clip is its own; the frame's applies when it is laid on)
  if (fresh) area = layer;
  r.set_blend(graphics::BlendMode::Alpha);
  r.fill_rect(area, paper);
  paint::DisplayPainter page_painter(allocator(), *fonts_, objects_);
  page_painter.paint(r, picture_->list, left - scroll_.x, top - scroll_.y, area, scroll_);
  r.end_retained();
  if (full || fresh) {
    drawn_version_ = content_version_;
    drawn_scroll_ = scroll_;
    changed_object_count_ = 0;
  }
  return true;
}

bool PageView::paint_from_thread(graphics::IRenderer2D& r, const graphics::Rect2D& layer, uint32_t paper) {
  if (!raster_.running()) {
    if (raster_tried_) return false;
    raster_tried_ = true;
    raster_.set_object_painter(objects_);
    if (!raster_.start(&PageView::raster_ready, this)) return false;
  }
  // a drawing when something changed: a new picture, a scroll, a new size, or objects whose pictures changed
  if (asked_version_ != content_version_ || asked_scroll_ != scroll_ || asked_w_ != layer.width || asked_h_ != layer.height || changed_object_count_) {
    raster_.request(picture_, content_version_, scroll_, layer.width, layer.height, paper, ArrayView<const uint32_t>(changed_objects_, changed_object_count_));
    asked_version_ = content_version_;
    asked_scroll_ = scroll_;
    asked_w_ = layer.width;
    asked_h_ = layer.height;
    changed_object_count_ = 0;
  }
  // What it finished goes into the retained layer (only the part that changed); the layer is laid on the frame. A renderer that keeps no layers gets
  // the whole finished picture every frame.
  auto upload = [&](const graphics::Surface& front, const graphics::Rect2D& damage) {
    if (front.width != layer.width || front.height != layer.height) return;   // (a drawing of the old size: the new one follows)
    const graphics::Rect2D whole{0, 0, front.width, front.height};
    graphics::Rect2D source = damage;
    if (!layers_unsupported_) {
      bool fresh = false;
      if (r.begin_retained(layer_key_, layer, {layer.x + damage.x, layer.y + damage.y, damage.width, damage.height}, &fresh)) {
        if (fresh) source = whole;
        r.set_blend(graphics::BlendMode::Replace);
        r.draw_image(front, source, layer.x + source.x, layer.y + source.y);
        r.set_blend(graphics::BlendMode::Alpha);
        r.end_retained();
        return;
      }
      layers_unsupported_ = true;
    }
    r.set_blend(graphics::BlendMode::Replace);
    r.draw_image(front, whole, layer.x, layer.y);
    r.set_blend(graphics::BlendMode::Alpha);
  };
  if (layers_unsupported_) {
    raster_.take(true, upload);
    return true;
  }
  raster_.take(false, upload);
  if (!layers_unsupported_ && !r.draw_retained(layer_key_, layer)) {   // (the layer was dropped, or the renderer is new: the whole finished picture again)
    raster_.take(true, upload);
    if (!layers_unsupported_) r.draw_retained(layer_key_, layer);
  }
  return true;   // (until the first drawing is finished the page is its paper)
}

void PageView::paint(Painter& painter) {
  const int32_t usable = static_cast<int32_t>(bounds_.width) - ScrollBar::kThickness;
  if (picture_mode_) {
    const uint32_t paper = picture_ && picture_->list.background() ? picture_->list.background() : kPaper;
    painter.fill({0, 0, bounds_.width, bounds_.height}, paper);
    measure();
    sync_scroll_bar();
    if (!picture_ || !fonts_ || usable <= 0) return;
    if (wide_) painter.fill({usable, viewport_h_, static_cast<uint32_t>(ScrollBar::kThickness), static_cast<uint32_t>(ScrollBar::kThickness)}, painter.theme().face);   // (between the bars)
    // the page is drawn in the area left of the scroll bar, clipped to what is visible of it
    const graphics::Rect2D clip = painter.clip_rect();
    const int32_t left = painter.origin_x(), top = painter.origin_y();
    int32_t x0 = left > static_cast<int32_t>(clip.x) ? left : static_cast<int32_t>(clip.x);
    int32_t y0 = top > static_cast<int32_t>(clip.y) ? top : static_cast<int32_t>(clip.y);
    int32_t x1 = static_cast<int32_t>(clip.x + clip.width), y1 = static_cast<int32_t>(clip.y + clip.height);
    if (x1 > left + usable) x1 = left + usable;
    if (y1 > top + viewport_h_) y1 = top + viewport_h_;
    if (x1 <= x0 || y1 <= y0) return;
    // The page is kept as a picture of its own between frames, drawn again only where it changed (all of it for a new picture or a scroll, the
    // rectangles of the objects whose pictures changed for a video frame), and laid on the frame; a renderer that keeps no layers gets it drawn straight.
    graphics::IRenderer2D& r = painter.renderer();
    const graphics::Rect2D layer{left, top, static_cast<uint32_t>(usable), static_cast<uint32_t>(viewport_h_)};
    const uint32_t opaque_paper = paper | 0xFF000000u;   // (the layer is laid on as it is: it must be opaque)
    if (paint_from_thread(r, layer, opaque_paper)) return paint_marks(r, painter, left, top, opaque_paper);
    const bool full = drawn_version_ != content_version_ || drawn_scroll_ != scroll_;
    bool laid = false;
    if (update_layer(r, layer, left, top, opaque_paper, full)) {
      laid = r.draw_retained(layer_key_, layer);
      if (!laid && update_layer(r, layer, left, top, opaque_paper, true)) laid = r.draw_retained(layer_key_, layer);   // (the layer was dropped, or the renderer is new)
    }
    if (laid) return paint_marks(r, painter, left, top, opaque_paper);
    graphics::Rect2D view{x0, y0, static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0)};
    paint::DisplayPainter page_painter(allocator(), *fonts_, objects_);
    page_painter.paint(r, picture_->list, left - scroll_.x, top - scroll_.y, view, scroll_);
    paint_marks(r, painter, left, top, opaque_paper);
    return;
  }
  const uint32_t paper = document_ && document_->page_background() ? document_->page_background() : kPaper;
  painter.fill({0, 0, bounds_.width, bounds_.height}, paper);
  measure();
  sync_scroll_bar();
  if (!document_) return;
  const uint32_t lines = layout_.line_count();
  for (uint32_t row = 0; row < rows_ && top_ + row < lines; ++row) {
    const uint32_t line = top_ + row;
    const int32_t y = static_cast<int32_t>(row) * kLineHeight;
    const uint32_t first = layout_.first_piece(line), end = layout_.end_piece(line);
    if (first < end) {   // a block with a background of its own is painted across the whole line
      const browser::Run& lead = document_->run(layout_.piece(first).run);
      if ((lead.flags & browser::kRunBlockBg) && lead.background) painter.fill({0, y, static_cast<uint32_t>(usable > 0 ? usable : 0), static_cast<uint32_t>(kLineHeight)}, lead.background);
    }
    for (uint32_t p = first; p < end; ++p) {
      const browser::Piece& piece = layout_.piece(p);
      const browser::Run& run = document_->run(piece.run);
      const int32_t x = kMargin + static_cast<int32_t>(piece.column) * Painter::kGlyphWidth;
      const int32_t width = static_cast<int32_t>(piece.length) * Painter::kGlyphWidth;
      const uint32_t ground = run.background ? run.background : paper;   // what the text is on
      const bool dark = is_dark(ground);
      if (run.object) {
        // an object is drawn once, from its first row - or from the first row on the screen when its top has scrolled off
        if (objects_ && (piece.from == 0 || line == top_)) {
          const int32_t top = (static_cast<int32_t>(line) - static_cast<int32_t>(piece.from) - static_cast<int32_t>(top_)) * kLineHeight;
          objects_->paint_object(painter.renderer(), run.node, static_cast<browser::ObjectKind>(run.object), painter.origin_x() + x, painter.origin_y() + top, piece.px_w, piece.px_h,
                                 painter.clip_rect());
        }
        continue;
      }
      if (run.flags & browser::kRunRule) {
        painter.fill({kMargin, y + kLineHeight / 2 - 1, static_cast<uint32_t>(usable > 2 * kMargin ? usable - 2 * kMargin : 1), 2}, run.color ? run.color : kRuleInk);
        continue;
      }
      if (run.background && !(run.flags & browser::kRunBlockBg)) painter.fill({x, y, static_cast<uint32_t>(width), static_cast<uint32_t>(kLineHeight)}, run.background);
      else if (!run.background && (run.flags & (browser::kRunCode | browser::kRunPre))) painter.fill({x, y, static_cast<uint32_t>(width), static_cast<uint32_t>(kLineHeight)}, dark ? kCodeShadeDark : kCodeShade);
      const bool link = run.link >= 0;
      uint32_t ink;
      if (run.color) ink = run.color;
      else if (link) ink = run.link == hover_ ? kHoverInk : dark ? kLinkInkDark : kLinkInk;
      else if (run.flags & browser::kRunHeading) ink = dark ? kHeadingInkDark : kHeadingInk;
      else ink = dark ? kInkDark : kInk;
      if (link && run.link == hover_) ink = kHoverInk;
      const StringView text = document_->run_text(piece.run).substr(piece.from, piece.length);
      painter.text(x, y, text, ink);
      if (run.flags & browser::kRunBold) painter.text(x + 1, y, text, ink);
      if (run.flags & browser::kRunUnderline) painter.fill({x, y + kLineHeight - 2, static_cast<uint32_t>(width), 1}, ink);
      if (run.flags & browser::kRunStrike) painter.fill({x, y + kLineHeight / 2, static_cast<uint32_t>(width), 1}, ink);
    }
  }
}

// --- What is on the page, for a program that works it ------------------------------------------------------

// The element around a node (or itself) that does something when it is clicked or typed in (its serial; 0: none).
static uint32_t acting_element(const browser::PagePicture& picture, uint32_t serial, StringView* kind = nullptr, const dom::Node** element = nullptr) {
  const dom::Node* n = picture.node(serial);
  for (; n; n = n->parent) {
    StringView what, type;
    if (n->is_tag("a") && dom::has_attribute(n, "href")) what = "link";
    else if (n->is_tag("button") || n->is_tag("summary")) what = "button";
    else if (n->is_tag("select")) what = "drop-down list";
    else if (n->is_tag("textarea")) what = "text box";
    else if (n->is_tag("input")) {
      (void)dom::get_attribute(n, "type", &type);
      what = type.equals_ignore_case("checkbox") ? "check box" : type.equals_ignore_case("radio") ? "radio button"
             : type.equals_ignore_case("submit") || type.equals_ignore_case("button") || type.equals_ignore_case("reset") || type.equals_ignore_case("image") ? "button" : "text box";
    }
    if (what.empty()) continue;
    if (kind) *kind = what;
    if (element) *element = n;
    return dom::framed_serial(dom::frame_tag_of(serial), n->serial);
  }
  return 0;
}

// Everything on the page that can be clicked or typed in, in the order it is drawn, and (text) the words on show.
bool PageView::page_elements(List<PageElement>* elements, String* text) const {
  if (!picture_) return true;
  const paint::DisplayList& list = picture_->list;
  paint::Affine open[32];      // the transforms around what is being read
  uint32_t window_depth = 0;   // the level from which on all is fixed to the window (0: none)
  uint32_t depth = 0;
  uint64_t last = ~uint64_t{0};
  uint32_t last_node = 0;
  int32_t baseline = INT32_MIN;
  for (uint64_t i = 0; i < list.count(); ++i) {
    const paint::Op& op = list.op(i);
    if (op.kind == paint::OpKind::PushTransform) {
      const paint::Affine around = depth && depth <= 32 ? open[depth - 1] : paint::Affine();
      if (depth < 32) open[depth] = around * list.transform(op.data, scroll_);
      ++depth;
      if (op.data == paint::kWindowTransform && window_depth == 0) window_depth = depth;
      continue;
    }
    if (op.kind == paint::OpKind::PopTransform) {
      if (depth == window_depth) window_depth = 0;
      depth -= depth > 0;
      continue;
    }
    const bool words = op.kind == paint::OpKind::Text && !(op.blur > 0);
    if ((!words && op.kind != paint::OpKind::Hit && op.kind != paint::OpKind::Object) || depth > 32) continue;
    paint::IRect area = op.rect;
    if (depth) {      // the box around the corners
      const paint::Affine& m = open[depth - 1];
      const double xs[4] = {m.x_of(area.x, area.y), m.x_of(area.right(), area.y), m.x_of(area.x, area.bottom()), m.x_of(area.right(), area.bottom())};
      const double ys[4] = {m.y_of(area.x, area.y), m.y_of(area.right(), area.y), m.y_of(area.x, area.bottom()), m.y_of(area.right(), area.bottom())};
      double l = xs[0], r = xs[0], t = ys[0], b = ys[0];
      for (uint32_t k = 1; k < 4; ++k) l = xs[k] < l ? xs[k] : l, r = xs[k] > r ? xs[k] : r, t = ys[k] < t ? ys[k] : t, b = ys[k] > b ? ys[k] : b;
      if (!(l > -1e8 && t > -1e8 && r < 1e8 && b < 1e8)) continue;
      area.x = static_cast<int32_t>(l), area.y = static_cast<int32_t>(t), area.width = static_cast<int32_t>(r - l), area.height = static_cast<int32_t>(b - t);
    }
    if (words && area.y < scroll_.y + viewport_h_ && area.bottom() > scroll_.y && area.x < scroll_.x + viewport_w_ && area.right() > scroll_.x) {
      if (baseline != INT32_MIN && op.baseline != baseline && !text->append("\n")) [[unlikely]] return false;
      baseline = op.baseline;
      if (!text->append(list.text(op))) [[unlikely]] return false;
    }
    if (!op.node) continue;
    StringView kind;
    const dom::Node* element = nullptr;
    const uint32_t node = last_node == op.node && last < elements->count() ? (*elements)[last].node : acting_element(*picture_, op.node, &kind, &element);
    if (!node) continue;
    if (last >= elements->count() || (*elements)[last].node != node) {
      last = elements->count();
      for (uint64_t k = elements->count(); k-- > 0;)
        if ((*elements)[k].node == node) {
          last = k;
          break;
        }
      if (last == elements->count()) {
        PageElement made(allocator());
        made.node = node;
        made.kind = kind;
        made.area = area;
        made.fixed = window_depth != 0;
        // What it is called when its text does not say it (or is what was typed into it).
        StringView name;
        const bool typed = kind == "text box" || kind == "drop-down list" || kind == "check box" || kind == "radio button";
        static constexpr StringView kNames[] = {"aria-label", "placeholder", "title", "name", "id"};
        for (const StringView attribute : kNames)
          if (name.empty() && (typed || attribute == kNames[0])) (void)dom::get_attribute(element, attribute, &name);
        if (!made.name.assign(name.trimmed()) || !elements->push_back(util::move(made))) [[unlikely]] return false;
      }
    }
    last_node = op.node;
    PageElement& e = (*elements)[last];
    const int32_t right = e.area.right() > area.right() ? e.area.right() : area.right(), bottom = e.area.bottom() > area.bottom() ? e.area.bottom() : area.bottom();
    // (a link broken over two lines is clicked on its first piece: the middle of a box around both may be beside it)
    if (e.area.empty()) e.area = area;
    else if (!area.empty() && area.y < e.area.bottom() && area.bottom() > e.area.y) {
      e.area.x = e.area.x < area.x ? e.area.x : area.x, e.area.y = e.area.y < area.y ? e.area.y : area.y;
      e.area.width = right - e.area.x, e.area.height = bottom - e.area.y;
    }
    if (words && !e.text.append(list.text(op))) [[unlikely]] return false;
  }
  return true;
}

void PageView::reveal_part(uint32_t key) {
  List<PageElement> elements(allocator());
  String text(allocator());
  if (!picture_mode_ || !page_elements(&elements, &text)) return;
  for (const PageElement& e : elements)
    if (e.node == key && !e.fixed) scroll_to_pixel({e.area.x >= scroll_.x && e.area.right() <= scroll_.x + viewport_w_ ? scroll_.x : e.area.x + e.area.width / 2 - viewport_w_ / 2, e.area.y + e.area.height / 2 - viewport_h_ / 2});
}

void PageView::describe(ControlDescription* out) const {
  out->is("web page");
  out->read_only = true;
  String text(allocator());
  if (!picture_mode_) {
    // A page of text: the lines on show, and the links in them.
    for (uint32_t line = top_; document_ && line < layout_.line_count() && line - top_ <= rows_; ++line) {
      for (uint32_t i = layout_.first_piece(line); i < layout_.end_piece(line); ++i) {
        const browser::Piece& piece = layout_.piece(i);
        if (document_->run(piece.run).object) continue;
        const StringView words = document_->run_text(piece.run).substr(piece.from, piece.length);
        if (!text.append(words)) break;
        const int32_t link = document_->run(piece.run).link;
        if (link < 0 || words.trimmed().empty()) continue;
        const Rect2D area{kMargin + static_cast<int32_t>(piece.column) * Painter::kGlyphWidth, static_cast<int32_t>(line - top_) * kLineHeight, static_cast<uint32_t>(words.size()) * Painter::kGlyphWidth, static_cast<uint32_t>(kLineHeight)};
        (void)out->add(words, intersect(area, {0, 0, bounds_.width, bounds_.height}), static_cast<uint32_t>(link), StringView(), "link");
      }
      (void)text.append("\n");
    }
    out->holds(text);
    return;
  }
  if (!picture_) return;
  List<PageElement> elements(allocator());
  if (!page_elements(&elements, &text)) return;
  out->holds(text);
  for (const PageElement& e : elements) {
    if (!out->wants_more()) break;
    // On show: where a click would find it (not what something covers, or a box around it hides).
    Rect2D area{};
    const int64_t x = int64_t{e.area.x} - scroll_.x, y = int64_t{e.area.y} - scroll_.y;
    if (y < viewport_h_ && y + e.area.height > 0 && x < viewport_w_ && x + e.area.width > 0) area = intersect({static_cast<int32_t>(x), static_cast<int32_t>(y), static_cast<uint32_t>(e.area.width), static_cast<uint32_t>(e.area.height)}, {0, 0, static_cast<uint32_t>(viewport_w_), static_cast<uint32_t>(viewport_h_)});
    paint::HitResult found;
    const bool there = area.width && area.height && hit(area.x + static_cast<int32_t>(area.width / 2), area.y + static_cast<int32_t>(area.height / 2), &found) && acting_element(*picture_, found.node) == e.node;
    ControlDescription::Part* p = out->add(e.name.empty() ? e.text : e.name, there ? area : Rect2D{}, e.node, StringView(), e.kind);
    if (!p) continue;
    if (!e.name.empty() && !e.text.empty()) (void)(p->text.append(": ") && p->text.append(e.text));
  }
}

}  // namespace gui
