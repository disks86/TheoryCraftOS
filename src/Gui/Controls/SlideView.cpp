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

#include "Gui/Controls/SlideView.hpp"

#include "Gui/ClipboardText.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace gui {

using presentation::Anchor;
using presentation::Box;
using presentation::DeckGroup;
using presentation::Placeholder;
using presentation::Shape;
using presentation::ShapeKind;
using presentation::SlideEdit;
using presentation::SlidePainter;
using wordprocessor::EditKind;
using wordprocessor::ListKind;
namespace text_mask = wordprocessor::text_mask;
namespace paragraph_mask = wordprocessor::paragraph_mask;

namespace {

constexpr int32_t kWheelStep = 48;
constexpr uint32_t kShapeFill = 0xFF4472C4, kShapeLine = 0xFF2F528F, kShapeText = 0xFFFFFFFF, kLineColor = 0xFF000000;
constexpr uint16_t kLineStep = 20;   // twips: a point

constexpr bool shown(uint32_t color) { return (color >> 24) != 0; }
constexpr int32_t absolute(int32_t v) { return v < 0 ? -v : v; }
constexpr int32_t clamp(int64_t v, int64_t low, int64_t high) { return static_cast<int32_t>(v < low ? low : v > high ? high : v); }

// The parts of `from` that `mask` names, put into `to`.
void merge_style(wordprocessor::TextStyle* to, uint32_t mask, const wordprocessor::TextStyle& from) {
  using wordprocessor::TextStyle;
  if (mask & text_mask::kFamily) to->family = from.family;
  if (mask & text_mask::kSize) to->size = from.size < TextStyle::kMinSize ? TextStyle::kMinSize : from.size > TextStyle::kMaxSize ? TextStyle::kMaxSize : from.size;
  if (mask & text_mask::kColor) to->color = from.color;
  constexpr struct {
    uint32_t mask;
    uint8_t flag;
  } flags[] = {{text_mask::kBold, TextStyle::kBold}, {text_mask::kItalic, TextStyle::kItalic}, {text_mask::kUnderline, TextStyle::kUnderline}, {text_mask::kStrike, TextStyle::kStrike}};
  for (const auto& entry : flags)
    if (mask & entry.mask) to->flags = static_cast<uint8_t>((to->flags & ~entry.flag) | (from.flags & entry.flag));
}

// What an empty placeholder asks for.
constexpr StringView hint_of(Placeholder placeholder) {
  return placeholder == Placeholder::Title ? StringView("Click to add title") : placeholder == Placeholder::Subtitle ? StringView("Click to add subtitle") : StringView("Click to add text");
}

constexpr StringView kind_name(ShapeKind kind) {
  constexpr StringView names[] = {"Text Box", "Rectangle", "Ellipse", "Line", "Picture"};
  return names[static_cast<uint32_t>(kind) % 5];
}

// How far (x, y) is from the segment a-b, squared, in pixels.
int64_t distance_squared(int32_t x, int32_t y, int32_t ax, int32_t ay, int32_t bx, int32_t by) {
  const int64_t dx = int64_t{bx} - ax, dy = int64_t{by} - ay, px = int64_t{x} - ax, py = int64_t{y} - ay;
  const int64_t length = dx * dx + dy * dy;
  if (length == 0) return px * px + py * py;
  const int64_t dot = px * dx + py * dy;
  if (dot <= 0) return px * px + py * py;
  if (dot >= length) return (int64_t{x} - bx) * (int64_t{x} - bx) + (int64_t{y} - by) * (int64_t{y} - by);
  const int64_t cross = px * dy - py * dx;
  return cross * cross / length;
}

}  // namespace

SlideView::SlideView(allocators::IAllocator& allocator, presentation::Deck& deck, font::FontSet& fonts)
    : Control(allocator),
      deck_(deck),
      painter_(allocator, fonts),
      vscroll_(allocator, Orientation::Vertical),
      hscroll_(allocator, Orientation::Horizontal),
      clip_shapes_(allocator),
      clip_text_(allocator),
      clip_shape_key_(allocator),
      clip_text_key_(allocator),
      clipboard_fallback_(allocator),
      context_(allocator) {
  vscroll_.on_value_changed(Handler::immediate(&SlideView::scrolled, this));
  hscroll_.on_value_changed(Handler::immediate(&SlideView::scrolled, this));
  vscroll_.set_step(kWheelStep);
  hscroll_.set_step(kWheelStep);
  add(&vscroll_);
  add(&hscroll_);
  vscroll_.set_visible(false);
  hscroll_.set_visible(false);
  context_.on_opening(Handler::immediate(&SlideView::opening, this));
  set_context_menu(&context_);
}

// --- Geometry ----------------------------------------------------------------------------------------------------------------------------

Rect2D SlideView::body_rect() const {
  const int32_t w = static_cast<int32_t>(bounds_.width) - 2 * kBorder - (show_v_ ? ScrollBar::kThickness : 0);
  const int32_t h = static_cast<int32_t>(bounds_.height) - 2 * kBorder - (show_h_ ? ScrollBar::kThickness : 0);
  return {kBorder, kBorder, static_cast<uint32_t>(w > 0 ? w : 0), static_cast<uint32_t>(h > 0 ? h : 0)};
}

int32_t SlideView::slide_x() const {
  const Rect2D body = body_rect();
  const int32_t width = static_cast<int32_t>(body.width), wide = slide_width();
  return body.x + (width >= wide + 2 * kMargin ? (width - wide) / 2 : kMargin - scroll_x_);
}

int32_t SlideView::slide_y() const {
  const Rect2D body = body_rect();
  const int32_t height = static_cast<int32_t>(body.height), tall = slide_height();
  return body.y + (height >= tall + 2 * kMargin ? (height - tall) / 2 : kMargin - scroll_y_);
}

Rect2D SlideView::slide_rect() const { return {slide_x(), slide_y(), static_cast<uint32_t>(slide_width()), static_cast<uint32_t>(slide_height())}; }

Rect2D SlideView::box_rect(const Box& box) const {
  const SlidePainter::PixelBox p = SlidePainter::pixel_box(box, shown_zoom_);
  return {slide_x() + p.x, slide_y() + p.y, static_cast<uint32_t>(p.width > 0 ? p.width : 0), static_cast<uint32_t>(p.height > 0 ? p.height : 0)};
}

Rect2D SlideView::shape_rect(uint32_t id) const {
  if (slide_ >= deck_.slide_count()) return Rect2D();
  const Shape* shape = slide().find(id);
  return shape ? box_rect(shape->box) : Rect2D();
}

const Shape* SlideView::selected() const { return selected_ != 0 && slide_ < deck_.slide_count() ? slide().find(selected_) : nullptr; }

uint32_t SlideView::shape_at(int32_t x, int32_t y) const {
  if (slide_ >= deck_.slide_count()) return 0;
  const presentation::Slide& s = slide();
  for (uint32_t i = s.shape_count(); i-- > 0;) {
    const Shape& shape = s.shape(i);
    const Rect2D r = box_rect(shape.box);
    if (shape.kind == ShapeKind::Line) {
      const int32_t right = r.x + static_cast<int32_t>(r.width), bottom = r.y + static_cast<int32_t>(r.height);
      const int32_t ax = shape.flip_h ? right : r.x, ay = shape.flip_v ? bottom : r.y, bx = shape.flip_h ? r.x : right, by = shape.flip_v ? r.y : bottom;
      const int32_t reach = SlidePainter::to_pixels(shape.line_width, shown_zoom_) / 2 + 4;
      if (distance_squared(x, y, ax, ay, bx, by) <= int64_t{reach} * reach) return shape.id;
      continue;
    }
    if (contains(Rect2D{r.x - 2, r.y - 2, r.width + 4, r.height + 4}, x, y)) return shape.id;
  }
  return 0;
}

Rect2D SlideView::handle_rect(const Shape& shape, const Box& box, bool flip_h, bool flip_v, int32_t handle) const {
  const Rect2D r = box_rect(box);
  const int32_t left = r.x, right = r.x + static_cast<int32_t>(r.width), top = r.y, bottom = r.y + static_cast<int32_t>(r.height);
  const int32_t middle_x = left + (right - left) / 2, middle_y = top + (bottom - top) / 2;
  int32_t x = left, y = top;
  if (shape.kind == ShapeKind::Line) {
    const bool start = handle == kTopLeft;
    x = (start != flip_h) ? left : right;
    y = (start != flip_v) ? top : bottom;
  } else {
    constexpr int8_t kAcross[kHandleCount] = {0, 1, 2, 2, 2, 1, 0, 0}, kDown[kHandleCount] = {0, 0, 0, 1, 2, 2, 2, 1};
    const uint32_t index = static_cast<uint32_t>(handle) % kHandleCount;
    x = kAcross[index] == 0 ? left : kAcross[index] == 1 ? middle_x : right;
    y = kDown[index] == 0 ? top : kDown[index] == 1 ? middle_y : bottom;
  }
  return {x - kHandle / 2, y - kHandle / 2, static_cast<uint32_t>(kHandle), static_cast<uint32_t>(kHandle)};
}

int32_t SlideView::handle_at(int32_t x, int32_t y) const {
  const Shape* shape = selected();
  if (!shape || editing_ || tool_ != SlideTool::Select) return kNoHandle;
  const bool line = shape->kind == ShapeKind::Line;
  for (int32_t handle = 0; handle < kHandleCount; ++handle) {
    if (line && handle != kTopLeft && handle != kBottomRight) continue;
    const Rect2D r = handle_rect(*shape, shape->box, shape->flip_h, shape->flip_v, handle);
    if (contains(Rect2D{r.x - 1, r.y - 1, r.width + 2, r.height + 2}, x, y)) return handle;
  }
  return kNoHandle;
}

void SlideView::update_zoom() {
  const int32_t full_w = static_cast<int32_t>(bounds_.width) - 2 * kBorder, full_h = static_cast<int32_t>(bounds_.height) - 2 * kBorder;
  const uint32_t wanted = zoom_ == 0 ? SlidePainter::fit_zoom(deck_, full_w - 2 * kMargin, full_h - 2 * kMargin) : SlidePainter::clamp_zoom(zoom_);
  if (wanted == shown_zoom_) return;
  shown_zoom_ = wanted;
  fire(moved_);
}

void SlideView::update_scroll_bars() {
  const int32_t thick = ScrollBar::kThickness;
  const int32_t full_w = static_cast<int32_t>(bounds_.width) - 2 * kBorder, full_h = static_cast<int32_t>(bounds_.height) - 2 * kBorder;
  const int32_t total_w = slide_width() + 2 * kMargin, total_h = slide_height() + 2 * kMargin;
  // (a slide that is fitted needs no bars, unless the view is too small even for the smallest zoom)
  show_v_ = total_h > full_h && full_w > thick;
  show_h_ = total_w > full_w - (show_v_ ? thick : 0) && full_h > thick;
  show_v_ = show_v_ || (show_h_ && total_h > full_h - thick && full_w > thick);
  const Rect2D body = body_rect();
  const int32_t page_w = body.width ? static_cast<int32_t>(body.width) : 1, page_h = body.height ? static_cast<int32_t>(body.height) : 1;
  const int32_t max_x = show_h_ && total_w > page_w ? total_w - page_w : 0, max_y = show_v_ && total_h > page_h ? total_h - page_h : 0;
  scroll_x_ = scroll_x_ < 0 ? 0 : scroll_x_ > max_x ? max_x : scroll_x_;
  scroll_y_ = scroll_y_ < 0 ? 0 : scroll_y_ > max_y ? max_y : scroll_y_;
  syncing_ = true;
  vscroll_.set_metrics(total_h, page_h);
  vscroll_.set_value(scroll_y_);
  hscroll_.set_metrics(total_w, page_w);
  hscroll_.set_value(scroll_x_);
  syncing_ = false;
  if (vscroll_.visible() != show_v_) vscroll_.set_visible(show_v_);
  if (hscroll_.visible() != show_h_) hscroll_.set_visible(show_h_);
}

void SlideView::scrolled(void* self, Control&) {
  auto* view = static_cast<SlideView*>(self);
  if (view->syncing_) return;
  view->scroll_y_ = view->vscroll_.value();
  view->scroll_x_ = view->hscroll_.value();
  view->invalidate();
}

void SlideView::layout() {
  update_zoom();
  update_scroll_bars();
  const int32_t w = static_cast<int32_t>(bounds_.width), h = static_cast<int32_t>(bounds_.height), thick = ScrollBar::kThickness;
  const int32_t vh = h - 2 * kBorder - (show_h_ ? thick : 0), hw = w - 2 * kBorder - (show_v_ ? thick : 0);
  place(vscroll_, {w - kBorder - thick, kBorder, static_cast<uint32_t>(thick), static_cast<uint32_t>(vh > 0 ? vh : 0)});
  place(hscroll_, {kBorder, h - kBorder - thick, static_cast<uint32_t>(hw > 0 ? hw : 0), static_cast<uint32_t>(thick)});
  Control::layout();
}

void SlideView::set_zoom(uint32_t percent) {
  UiGuard lock(this);
  zoom_ = percent == 0 ? 0 : SlidePainter::clamp_zoom(percent);
  update_zoom();
  update_scroll_bars();
  invalidate();
  fire(moved_);
}

// --- State ------------------------------------------------------------------------------------------------------------------------------

void SlideView::changed() {
  invalidate();
  fire(changed_);
}

void SlideView::moved() {
  invalidate();
  fire(moved_);
}

void SlideView::fail(Status status) {
  last_failure_ = status;
  fire(failed_);
}

void SlideView::show_slide(uint32_t index) {
  UiGuard lock(this);
  end_text_edit();
  const uint32_t count = deck_.slide_count();
  const uint32_t wanted = count == 0 ? 0 : index < count ? index : count - 1;
  selected_ = 0;
  drag_ = Drag::None;
  slide_ = wanted;
  scroll_x_ = scroll_y_ = 0;
  update_scroll_bars();
  moved();
}

void SlideView::deck_changed() {
  UiGuard lock(this);
  editing_ = false;
  has_pending_ = false;
  selected_ = 0;
  drag_ = Drag::None;
  const uint32_t count = deck_.slide_count();
  slide_ = count == 0 ? 0 : slide_ < count ? slide_ : count - 1;
  update_zoom();
  update_scroll_bars();
  moved();
}

void SlideView::drop_selection() {
  end_text_edit();
  if (selected_ == 0) return;
  selected_ = 0;
  moved();
}

void SlideView::select_shape(uint32_t id) {
  UiGuard lock(this);
  if (id == selected_ && !editing_) return;
  end_text_edit();
  selected_ = slide_ < deck_.slide_count() && slide().find(id) ? id : 0;
  deck_.break_typing();
  moved();
}

void SlideView::set_tool(SlideTool tool) {
  UiGuard lock(this);
  if (tool_ == tool) return;
  tool_ = tool;
  moved();
}

const wordprocessor::Document* SlideView::document() const {
  const Shape* shape = selected();
  return shape && shape->has_text_body() && shape->text.paragraph_count() != 0 ? &shape->text : nullptr;
}

bool SlideView::has_text_target() const { return document() != nullptr; }

bool SlideView::begin_text_edit(bool select_all) {
  UiGuard lock(this);
  const wordprocessor::Document* doc = document();
  if (!doc) return false;
  editing_ = true;
  caret_ = doc->end();
  anchor_ = select_all ? doc->start() : caret_;
  wanted_x_ = -1;
  has_pending_ = false;
  deck_.break_typing();
  moved();
  return true;
}

void SlideView::end_text_edit() {
  UiGuard lock(this);
  if (!editing_) return;
  editing_ = false;
  has_pending_ = false;
  deck_.break_typing();
  // A text box that was made and left empty is not kept: there is nothing to see of it.
  const Shape* shape = selected();
  if (shape && shape->kind == ShapeKind::TextBox && shape->placeholder == Placeholder::None && shape->text_empty() && !shown(shape->fill) && !shown(shape->line)) {
    delete_shape();
    return;
  }
  moved();
}

SlideView::Range SlideView::text_selection() const {
  const wordprocessor::Document* doc = document();
  return doc && editing_ ? doc->ordered(Range{anchor_, caret_}) : Range();
}

// --- Shapes -----------------------------------------------------------------------------------------------------------------------------

Box SlideView::default_box(ShapeKind kind) const {
  const uint32_t w = kind == ShapeKind::TextBox ? 7200 : 3600, h = kind == ShapeKind::TextBox ? 900 : kind == ShapeKind::Line ? 0 : 2400;
  const uint32_t width = w < deck_.width() ? w : deck_.width(), height = h < deck_.height() ? h : deck_.height();
  return Box{static_cast<int32_t>((deck_.width() - width) / 2), static_cast<int32_t>((deck_.height() - height) / 2), width, height};
}

bool SlideView::add_shape(ShapeKind kind, const Box& box, bool flip_h, bool flip_v) {
  end_text_edit();
  SlideEdit edit(deck_, slide_);
  if (!edit) [[unlikely]] {
    fail(Status::OutOfMemory);
    return false;
  }
  // A drawn shape has its text in the middle, in white on its blue; a text box starts as plain text on the slide.
  TextStyle style = presentation::placeholder_text_style(Placeholder::None);
  ParagraphStyle paragraph;
  const bool drawn = kind == ShapeKind::Rectangle || kind == ShapeKind::Ellipse;
  if (drawn) {
    style.color = kShapeText;
    paragraph.alignment = wordprocessor::Alignment::Center;
  }
  Shape* shape = edit.slide().add_shape(kind, box, style, paragraph);
  if (!shape) [[unlikely]] {
    const bool full = edit.slide().shape_count() >= presentation::Slide::kMaxShapes;
    edit.cancel();
    fail(full ? Status::TooLarge : Status::OutOfMemory);
    return false;
  }
  shape->flip_h = flip_h;
  shape->flip_v = flip_v;
  if (drawn) {
    shape->fill = kShapeFill;
    shape->line = kShapeLine;
    shape->anchor = Anchor::Middle;
  } else if (kind == ShapeKind::Line) {
    shape->line = kLineColor;
    shape->line_width = 30;
  }
  selected_ = shape->id;
  edit.commit();
  changed();
  if (kind == ShapeKind::TextBox) (void)begin_text_edit(false);
  else moved();
  return true;
}

bool SlideView::insert_shape(ShapeKind kind) {
  UiGuard lock(this);
  if (kind == ShapeKind::Picture || slide_ >= deck_.slide_count()) return false;
  return add_shape(kind, default_box(kind), false, false);
}

bool SlideView::insert_picture(const SharedPointer<const presentation::Picture>& picture) {
  UiGuard lock(this);
  if (!picture || picture->image.empty() || slide_ >= deck_.slide_count()) return false;
  // A pixel of the picture is a pixel at 100% (15 twips); a picture larger than the slide is made to fit, its proportions kept.
  uint64_t width = uint64_t{picture->image.width()} * 15, height = uint64_t{picture->image.height()} * 15;
  if (width > deck_.width()) {
    height = height * deck_.width() / width;
    width = deck_.width();
  }
  if (height > deck_.height()) {
    width = width * deck_.height() / height;
    height = deck_.height();
  }
  width = width < Shape::kMinSize ? Shape::kMinSize : width;
  height = height < Shape::kMinSize ? Shape::kMinSize : height;
  const Box box{static_cast<int32_t>((deck_.width() - width) / 2), static_cast<int32_t>((deck_.height() - height) / 2), static_cast<uint32_t>(width), static_cast<uint32_t>(height)};
  end_text_edit();
  SlideEdit edit(deck_, slide_);
  Shape* shape = edit ? edit.slide().add_shape(ShapeKind::Picture, box) : nullptr;
  if (!shape) [[unlikely]] {
    if (edit) edit.cancel();
    fail(Status::OutOfMemory);
    return false;
  }
  shape->picture = picture;
  selected_ = shape->id;
  edit.commit();
  changed();
  moved();
  return true;
}

void SlideView::commit_box(const Box& wanted, bool flip_h, bool flip_v) {
  const Shape* shape = selected();
  if (!shape) return;
  Box box = wanted;
  if (shape->kind != ShapeKind::Line) {
    box.width = box.width < Shape::kMinSize ? Shape::kMinSize : box.width;
    box.height = box.height < Shape::kMinSize ? Shape::kMinSize : box.height;
  }
  // (a shape may hang over the edge of the slide, but not leave it altogether)
  const int32_t reach = static_cast<int32_t>(presentation::Deck::kMaxSide);
  box.x = clamp(box.x, -reach, reach);
  box.y = clamp(box.y, -reach, reach);
  box.width = box.width > presentation::Deck::kMaxSide ? presentation::Deck::kMaxSide : box.width;
  box.height = box.height > presentation::Deck::kMaxSide ? presentation::Deck::kMaxSide : box.height;
  if (box == shape->box && flip_h == shape->flip_h && flip_v == shape->flip_v) return;
  SlideEdit edit(deck_, slide_, presentation::EditKind::Other, selected_);
  if (!edit) [[unlikely]] {
    fail(Status::OutOfMemory);
    return;
  }
  Shape* target = mutable_shape(edit);
  target->box = box;
  target->flip_h = flip_h;
  target->flip_v = flip_v;
  edit.commit();
  changed();
  moved();
}

void SlideView::nudge(int32_t dx, int32_t dy, bool size) {
  const Shape* shape = selected();
  if (!shape) return;
  Box box = shape->box;
  if (size) {
    const int64_t least = shape->kind == ShapeKind::Line ? 0 : Shape::kMinSize;
    box.width = static_cast<uint32_t>(clamp(int64_t{box.width} + dx, least, presentation::Deck::kMaxSide));
    box.height = static_cast<uint32_t>(clamp(int64_t{box.height} + dy, least, presentation::Deck::kMaxSide));
  } else {
    box.x += dx;
    box.y += dy;
  }
  commit_box(box, shape->flip_h, shape->flip_v);
}

void SlideView::cycle(int32_t direction) {
  const presentation::Slide& s = slide();
  const int32_t count = static_cast<int32_t>(s.shape_count());
  if (count == 0) return;
  const int32_t at = selected_ ? s.index_of(selected_) : -1;
  const int32_t next = at < 0 ? (direction > 0 ? 0 : count - 1) : (at + direction + count) % count;
  select_shape(s.shape(static_cast<uint32_t>(next)).id);
}

void SlideView::delete_shape() {
  if (!selected()) return;
  SlideEdit edit(deck_, slide_);
  if (!edit) [[unlikely]] {
    fail(Status::OutOfMemory);
    return;
  }
  (void)edit.slide().remove_shape(selected_);
  edit.commit();
  selected_ = 0;
  editing_ = false;
  changed();
  moved();
}

bool SlideView::paste_shape(const Shape& source, bool offset) {
  end_text_edit();
  SlideEdit edit(deck_, slide_);
  Shape* copy = edit ? edit.slide().add_copy(source) : nullptr;
  if (!copy) [[unlikely]] {
    const bool full = edit && edit.slide().shape_count() >= presentation::Slide::kMaxShapes;
    if (edit) edit.cancel();
    fail(full ? Status::TooLarge : Status::OutOfMemory);
    return false;
  }
  copy->placeholder = Placeholder::None;   // (a slide has one title: the copy is an ordinary text box)
  if (offset) {
    copy->box.x += kPasteOffset;
    copy->box.y += kPasteOffset;
  }
  selected_ = copy->id;
  edit.commit();
  changed();
  moved();
  return true;
}

bool SlideView::duplicate() {
  UiGuard lock(this);
  const Shape* shape = selected();
  if (!shape) return false;
  // (the copy is made from a copy: adding to the slide may move the original)
  presentation::Slide holder(allocator());
  const Shape* held = holder.add_copy(*shape);
  if (!held) [[unlikely]] {
    fail(Status::OutOfMemory);
    return false;
  }
  return paste_shape(*held, true);
}

bool SlideView::can_bring_to_front() const {
  const Shape* shape = selected();
  return shape && static_cast<uint32_t>(slide().index_of(selected_)) + 1 < slide().shape_count();
}

bool SlideView::can_send_to_back() const { return selected() && slide().index_of(selected_) > 0; }

void SlideView::bring_to_front() {
  UiGuard lock(this);
  if (!can_bring_to_front()) return;
  SlideEdit edit(deck_, slide_, presentation::EditKind::Other, selected_);
  if (!edit) [[unlikely]] return fail(Status::OutOfMemory);
  (void)edit.slide().bring_to_front(selected_);
  edit.commit();
  changed();
  moved();
}

void SlideView::send_to_back() {
  UiGuard lock(this);
  if (!can_send_to_back()) return;
  SlideEdit edit(deck_, slide_, presentation::EditKind::Other, selected_);
  if (!edit) [[unlikely]] return fail(Status::OutOfMemory);
  (void)edit.slide().send_to_back(selected_);
  edit.commit();
  changed();
  moved();
}

void SlideView::set_fill(uint32_t color) {
  UiGuard lock(this);
  const Shape* shape = selected();
  if (!shape || !shape->has_text_body() || shape->fill == color) return;
  SlideEdit edit(deck_, slide_, presentation::EditKind::Other, selected_);
  if (!edit) [[unlikely]] return fail(Status::OutOfMemory);
  mutable_shape(edit)->fill = color;
  edit.commit();
  changed();
  moved();
}

void SlideView::set_line(uint32_t color) {
  UiGuard lock(this);
  const Shape* shape = selected();
  if (!shape || shape->kind == ShapeKind::Picture || shape->line == color) return;
  SlideEdit edit(deck_, slide_, presentation::EditKind::Other, selected_);
  if (!edit) [[unlikely]] return fail(Status::OutOfMemory);
  Shape* target = mutable_shape(edit);
  target->line = color;
  if (shown(color) && target->line_width == 0) target->line_width = Shape::kDefaultLineWidth;
  edit.commit();
  changed();
  moved();
}

void SlideView::change_line_width(int32_t steps) {
  UiGuard lock(this);
  const Shape* shape = selected();
  if (!shape || shape->kind == ShapeKind::Picture) return;
  const int32_t width = clamp(int64_t{shape->line_width} + int64_t{steps} * kLineStep, kLineStep / 2, Shape::kMaxLineWidth);
  if (width == shape->line_width && shown(shape->line)) return;
  SlideEdit edit(deck_, slide_, presentation::EditKind::Other, selected_);
  if (!edit) [[unlikely]] return fail(Status::OutOfMemory);
  Shape* target = mutable_shape(edit);
  target->line_width = static_cast<uint16_t>(width);
  if (!shown(target->line)) target->line = kLineColor;   // (a thicker line is a line that shows)
  edit.commit();
  changed();
  moved();
}

void SlideView::set_anchor(Anchor anchor) {
  UiGuard lock(this);
  const Shape* shape = selected();
  if (!shape || !shape->has_text_body() || shape->anchor == anchor) return;
  SlideEdit edit(deck_, slide_, presentation::EditKind::Other, selected_);
  if (!edit) [[unlikely]] return fail(Status::OutOfMemory);
  mutable_shape(edit)->anchor = anchor;
  edit.commit();
  changed();
  moved();
}

void SlideView::set_background(uint32_t color, bool every_slide) {
  UiGuard lock(this);
  if (slide_ >= deck_.slide_count()) return;
  const uint32_t opaque = color | 0xFF000000u;
  DeckGroup group(deck_);
  const uint32_t first = every_slide ? 0 : slide_, end = every_slide ? deck_.slide_count() : slide_ + 1;
  bool any = false;
  for (uint32_t index = first; index < end; ++index) {
    if (deck_.slide(index).background == opaque) continue;
    SlideEdit edit(deck_, index);
    if (!edit) [[unlikely]] {
      fail(Status::OutOfMemory);
      break;
    }
    edit.slide().background = opaque;
    any = true;
  }
  if (any) changed();
}

void SlideView::set_transition(presentation::Transition transition, bool every_slide) {
  UiGuard lock(this);
  if (slide_ >= deck_.slide_count()) return;
  DeckGroup group(deck_);
  const uint32_t first = every_slide ? 0 : slide_, end = every_slide ? deck_.slide_count() : slide_ + 1;
  bool any = false;
  for (uint32_t index = first; index < end; ++index) {
    if (deck_.slide(index).transition == transition) continue;
    SlideEdit edit(deck_, index);
    if (!edit) [[unlikely]] {
      fail(Status::OutOfMemory);
      break;
    }
    edit.slide().transition = transition;
    any = true;
  }
  if (any) changed();
}

// --- Undo -------------------------------------------------------------------------------------------------------------------------------

void SlideView::undo() {
  UiGuard lock(this);
  presentation::Deck::Change where;
  editing_ = false;   // (the text that was being edited may be another object afterwards)
  has_pending_ = false;
  drag_ = Drag::None;
  if (!deck_.undo(&where)) return moved();
  const uint32_t count = deck_.slide_count();
  slide_ = where.slide < count ? where.slide : count - 1;
  selected_ = where.shape != 0 && slide().find(where.shape) ? where.shape : 0;
  changed();
  moved();
  fire(slide_changed_);
}

void SlideView::redo() {
  UiGuard lock(this);
  presentation::Deck::Change where;
  editing_ = false;
  has_pending_ = false;
  drag_ = Drag::None;
  if (!deck_.redo(&where)) return moved();
  const uint32_t count = deck_.slide_count();
  slide_ = where.slide < count ? where.slide : count - 1;
  selected_ = where.shape != 0 && slide().find(where.shape) ? where.shape : 0;
  changed();
  moved();
  fire(slide_changed_);
}

// --- Text -------------------------------------------------------------------------------------------------------------------------------

SlidePainter::TextFrame SlideView::text_frame() {
  const Shape* shape = selected();
  return shape ? painter_.text_frame(*shape, shown_zoom_) : SlidePainter::TextFrame();
}

SlideView::Position SlideView::position_at(int32_t x, int32_t y) {
  const SlidePainter::TextFrame frame = text_frame();
  if (!frame.layout || frame.layout->line_count() == 0) return Position();
  return frame.layout->hit(0, x - slide_x() - frame.x, y - slide_y() - frame.y);
}

Rect2D SlideView::caret_rect() {
  UiGuard lock(this);
  if (!editing_) return Rect2D();
  const SlidePainter::TextFrame frame = text_frame();
  if (!frame.layout || frame.layout->line_count() == 0) return Rect2D();
  const wordprocessor::DocumentLayout::Caret at = frame.layout->caret(caret_);
  if (at.page != 0) return Rect2D();
  return {slide_x() + frame.x + at.x, slide_y() + frame.y + at.y, shown_zoom_ >= 150 ? 2u : 1u, static_cast<uint32_t>(at.height)};
}

void SlideView::after_text_change() {
  if (const wordprocessor::Document* doc = document()) {
    caret_ = doc->clamp(caret_);
    anchor_ = doc->clamp(anchor_);
  }
  wanted_x_ = -1;
  has_pending_ = false;
  changed();
  moved();
}

bool SlideView::edit_text(Range range, StringView text, EditKind kind) {
  if (!editing_ || !document()) return false;
  const presentation::EditKind deck_kind = kind == EditKind::Typing ? presentation::EditKind::Typing : kind == EditKind::Erasing ? presentation::EditKind::Erasing : presentation::EditKind::Other;
  SlideEdit edit(deck_, slide_, deck_kind, selected_);
  if (!edit) [[unlikely]] {
    fail(Status::OutOfMemory);
    return false;
  }
  Position end;
  const Status status = mutable_shape(edit)->text.replace(range, text, has_pending_ ? &pending_style_ : nullptr, kind, &end);
  if (status != Status::Ok) [[unlikely]] {
    edit.cancel();
    fail(status);
    return false;
  }
  edit.commit();
  caret_ = anchor_ = end;
  after_text_change();
  return true;
}

bool SlideView::insert_text(StringView text) {
  UiGuard lock(this);
  if (!editing_ && !begin_text_edit(false)) return false;
  return edit_text(text_selection(), text, EditKind::Other);
}

void SlideView::move_caret(Position position, bool extend, bool keep_column) {
  const wordprocessor::Document* doc = document();
  if (!doc) return;
  caret_ = doc->clamp(position);
  if (!extend) anchor_ = caret_;
  if (!keep_column) wanted_x_ = -1;
  has_pending_ = false;
  deck_.break_typing();
  moved();
}

void SlideView::move_vertically(int32_t lines, bool extend) {
  const wordprocessor::Document* doc = document();
  const SlidePainter::TextFrame frame = text_frame();
  if (!doc || !frame.layout || frame.layout->line_count() == 0) return;
  const wordprocessor::DocumentLayout& layout = *frame.layout;
  const uint32_t index = layout.line_of(caret_);
  const int32_t x = wanted_x_ >= 0 ? wanted_x_ : layout.x_of(layout.placed(index), caret_.offset);
  const int64_t target = int64_t{index} + lines;
  if (target < 0) move_caret(doc->start(), extend, true);
  else if (target >= layout.line_count()) move_caret(doc->end(), extend, true);
  else move_caret(layout.position_on_line(static_cast<uint32_t>(target), x), extend, true);
  wanted_x_ = x;
}

void SlideView::erase_backwards(bool word) {
  const wordprocessor::Document* doc = document();
  if (!doc) return;
  if (has_text_selection()) {
    (void)edit_text(text_selection(), StringView(), EditKind::Other);
    return;
  }
  if (caret_.offset == 0) {
    // At the start of a paragraph: first its bullet goes, then its indent, and only then is it joined to the one before.
    const ParagraphStyle& style = doc->paragraph(caret_.paragraph).style();
    const uint32_t mask = style.list != ListKind::None ? paragraph_mask::kList : (style.left_indent != 0 || style.first_indent != 0) ? paragraph_mask::kLeftIndent | paragraph_mask::kFirstIndent : 0;
    if (mask != 0) {
      set_paragraph_style(mask, ParagraphStyle());
      return;
    }
  }
  const Position from = word ? doc->previous_word(caret_) : doc->previous_character(caret_);
  if (!(from == caret_)) (void)edit_text(Range{from, caret_}, StringView(), word ? EditKind::Other : EditKind::Erasing);
}

void SlideView::select_all() {
  UiGuard lock(this);
  const wordprocessor::Document* doc = document();
  if (!doc) return;
  if (!editing_) {
    (void)begin_text_edit(true);
    return;
  }
  anchor_ = doc->start();
  move_caret(doc->end(), true);
}

// --- Formatting -------------------------------------------------------------------------------------------------------------------------

SlideView::Range SlideView::formatting_range() const {
  const wordprocessor::Document* doc = document();
  if (!doc) return Range();
  return editing_ ? doc->ordered(Range{anchor_, caret_}) : Range{doc->start(), doc->end()};
}

SlideView::TextStyle SlideView::text_style(uint32_t* same) const {
  UiGuard lock(this);
  uint32_t all = text_mask::kAll;
  TextStyle style;
  const wordprocessor::Document* doc = document();
  if (!doc) all = 0;
  else if (editing_ && has_pending_ && !has_text_selection()) style = pending_style_;
  else style = doc->common_style(formatting_range(), &all);
  if (same) *same = all;
  return style;
}

void SlideView::set_text_style(uint32_t mask, const TextStyle& style) {
  UiGuard lock(this);
  const wordprocessor::Document* doc = document();
  if (!doc) return;
  if (editing_ && !has_text_selection()) {
    // Nothing selected: what is typed next.
    TextStyle next = has_pending_ ? pending_style_ : doc->typing_style(caret_);
    merge_style(&next, mask, style);
    pending_style_ = next;
    has_pending_ = true;
    fire(moved_);
    return;
  }
  SlideEdit edit(deck_, slide_, presentation::EditKind::Other, selected_);
  if (!edit) [[unlikely]] return fail(Status::OutOfMemory);
  Shape* shape = mutable_shape(edit);
  if (shape->text_empty()) {
    // (a shape without text yet: what is typed into it later)
    TextStyle next = shape->text.typing_style(shape->text.start());
    merge_style(&next, mask, style);
    shape->text.set_last_empty_style(next);
  } else {
    const Status status = shape->text.set_text_style(formatting_range(), mask, style);
    if (status != Status::Ok) [[unlikely]] {
      edit.cancel();
      return fail(status);
    }
  }
  edit.commit();
  const Position caret = caret_, anchor = anchor_;
  after_text_change();
  caret_ = caret;
  anchor_ = anchor;
}

void SlideView::toggle(uint8_t flag) {
  UiGuard lock(this);
  const uint32_t mask = flag == TextStyle::kBold ? text_mask::kBold : flag == TextStyle::kItalic ? text_mask::kItalic : flag == TextStyle::kUnderline ? text_mask::kUnderline
                        : flag == TextStyle::kStrike ? text_mask::kStrike : 0;
  if (mask == 0 || !document()) return;
  uint32_t same = 0;
  const TextStyle now = text_style(&same);
  TextStyle wanted;
  wanted.flags = ((same & mask) && (now.flags & flag)) ? 0 : flag;
  set_text_style(mask, wanted);
}

SlideView::ParagraphStyle SlideView::paragraph_style(uint32_t* same) const {
  UiGuard lock(this);
  uint32_t all = paragraph_mask::kAll;
  ParagraphStyle style;
  const wordprocessor::Document* doc = document();
  if (!doc) all = 0;
  else style = doc->common_paragraph_style(formatting_range(), &all);
  if (same) *same = all;
  return style;
}

void SlideView::set_paragraph_style(uint32_t mask, const ParagraphStyle& style) {
  UiGuard lock(this);
  if (!document()) return;
  SlideEdit edit(deck_, slide_, presentation::EditKind::Other, selected_);
  if (!edit) [[unlikely]] return fail(Status::OutOfMemory);
  const Status status = mutable_shape(edit)->text.set_paragraph_style(formatting_range(), mask, style);
  if (status != Status::Ok) [[unlikely]] {
    edit.cancel();
    return fail(status);
  }
  edit.commit();
  const bool pending = has_pending_;
  after_text_change();
  has_pending_ = pending;   // (the paragraph changed, not what is typed next)
}

void SlideView::change_indent(int32_t steps) {
  UiGuard lock(this);
  if (!document()) return;
  ParagraphStyle style = paragraph_style();
  const int32_t wanted = int32_t{style.left_indent} + steps * ParagraphStyle::kIndentStep;
  const int32_t clamped = wanted < 0 ? 0 : wanted > ParagraphStyle::kMaxIndent ? ParagraphStyle::kMaxIndent : wanted;
  if (clamped == style.left_indent) return;
  style.left_indent = static_cast<uint16_t>(clamped);
  set_paragraph_style(paragraph_mask::kLeftIndent, style);
}

// --- The clipboard ----------------------------------------------------------------------------------------------------------------------

bool SlideView::can_paste() const {
  kernel::Clipboard* shared = clipboard();
  return shared ? shared->has_text() : !clipboard_fallback_.empty();
}

bool SlideView::copy_selection() {
  UiGuard lock(this);
  String text(allocator());
  if (editing_) {
    const wordprocessor::Document* doc = document();
    if (!doc || !has_text_selection()) return false;
    if (!doc->text_of(text_selection(), &text) || !clipboard_put_text(clipboard(), &clipboard_fallback_, text.view())) return false;
    // The same with its formatting, for a paste back into a slide.
    if (doc->copy_range(text_selection(), &clip_text_) != Status::Ok || !clip_text_key_.assign(text.view())) clip_text_key_.clear();
    clip_shape_key_.clear();
    return true;
  }
  const Shape* shape = selected();
  if (!shape) return false;
  // Other programs get the shape's words (or, of a shape without any, what it is); a slide view gets the shape.
  if (shape->has_text_body() && !shape->text_empty() && !shape->text.text(&text)) [[unlikely]] return false;
  if (text.empty() && !text.assign(kind_name(shape->kind))) [[unlikely]] return false;
  while (clip_shapes_.shape_count() != 0) (void)clip_shapes_.remove_shape(clip_shapes_.shape(0).id);
  if (!clip_shapes_.add_copy(*shape) || !clipboard_put_text(clipboard(), &clipboard_fallback_, text.view()) || !clip_shape_key_.assign(text.view())) {
    clip_shape_key_.clear();
    return false;
  }
  clip_text_key_.clear();
  return true;
}

bool SlideView::cut_selection() {
  UiGuard lock(this);
  if (!copy_selection()) return false;
  delete_selection();
  return true;
}

void SlideView::delete_selection() {
  UiGuard lock(this);
  if (!editing_) return delete_shape();
  if (has_text_selection()) (void)edit_text(text_selection(), StringView(), EditKind::Other);
}

void SlideView::paste() {
  UiGuard lock(this);
  String text(allocator());
  if (slide_ >= deck_.slide_count() || !clipboard_get_text(clipboard(), clipboard_fallback_, &text) || text.empty()) return;
  if (editing_) {
    if (!clip_text_key_.empty() && clip_text_key_.view() == text.view() && clip_text_.paragraph_count() != 0) {
      SlideEdit edit(deck_, slide_, presentation::EditKind::Other, selected_);
      if (!edit) [[unlikely]] return fail(Status::OutOfMemory);
      Position end;
      const Status status = mutable_shape(edit)->text.replace_with(text_selection(), clip_text_, &end);
      if (status != Status::Ok) [[unlikely]] {
        edit.cancel();
        return fail(status);
      }
      edit.commit();
      caret_ = anchor_ = end;
      after_text_change();
      return;
    }
    (void)edit_text(text_selection(), text.view(), EditKind::Other);
    return;
  }
  if (!clip_shape_key_.empty() && clip_shape_key_.view() == text.view() && clip_shapes_.shape_count() != 0) {
    // (next to the original while that is on this slide; where it was, on another)
    (void)paste_shape(clip_shapes_.shape(0), true);
    return;
  }
  // Text from elsewhere: a new text box that holds it, as one step.
  DeckGroup group(deck_);
  if (!add_shape(ShapeKind::TextBox, default_box(ShapeKind::TextBox), false, false)) return;
  if (!edit_text(text_selection(), text.view(), EditKind::Other)) {
    editing_ = false;
    delete_shape();
  }
}

// --- The context menu -------------------------------------------------------------------------------------------------------------------

void SlideView::prepare_context_menu(int32_t x, int32_t y) {
  if (x < 0 || y < 0) return;   // (from the keyboard: for what is selected)
  if (editing_ && contains(shape_rect(selected_), x, y)) {
    const Position at = position_at(x, y);
    const Range chosen = text_selection();
    if (!has_text_selection() || at < chosen.start || chosen.end < at) move_caret(at, false);
    return;
  }
  select_shape(shape_at(x, y));
}

void SlideView::build_context_menu() {
  if (!cut_item_) {
    cut_item_ = context_.add_item("Cut", {&SlideView::run_cut, this}, "Ctrl+X");
    copy_item_ = context_.add_item("Copy", {&SlideView::run_copy, this}, "Ctrl+C");
    paste_item_ = context_.add_item("Paste", {&SlideView::run_paste, this}, "Ctrl+V");
    delete_item_ = context_.add_item("Delete", {&SlideView::run_delete, this}, "Del");
    context_.add_separator();
    front_item_ = context_.add_item("Bring to Front", {&SlideView::run_front, this});
    back_item_ = context_.add_item("Send to Back", {&SlideView::run_back, this});
  }
  if (cut_item_) cut_item_->set_enabled(can_copy());
  if (copy_item_) copy_item_->set_enabled(can_copy());
  if (paste_item_) paste_item_->set_enabled(can_paste());
  if (delete_item_) delete_item_->set_enabled(can_copy());
  if (front_item_) front_item_->set_enabled(can_bring_to_front());
  if (back_item_) back_item_->set_enabled(can_send_to_back());
}

// --- Painting ---------------------------------------------------------------------------------------------------------------------------

void SlideView::paint(Painter& painter) {
  const Theme& t = painter.theme();
  const Rect2D all{0, 0, bounds_.width, bounds_.height};
  painter.fill(all, t.shadow);   // the desk the slide lies on
  painter.bevel(all, true);
  if (show_h_ && show_v_)
    painter.fill({static_cast<int32_t>(bounds_.width) - kBorder - ScrollBar::kThickness, static_cast<int32_t>(bounds_.height) - kBorder - ScrollBar::kThickness,
                  static_cast<uint32_t>(ScrollBar::kThickness), static_cast<uint32_t>(ScrollBar::kThickness)}, t.face);
  if (slide_ >= deck_.slide_count()) return;
  const Rect2D body = body_rect();
  painter.push_frame(body);
  if (!painter.clip_empty()) {
    const presentation::Slide& s = slide();
    // (inside the frame, positions are the body's: the control's less the border)
    const int32_t left = slide_x() - body.x, top = slide_y() - body.y;
    const Rect2D sheet{left, top, static_cast<uint32_t>(slide_width()), static_cast<uint32_t>(slide_height())};
    painter.outline({sheet.x - 1, sheet.y - 1, sheet.width + 2, sheet.height + 2}, t.dark);
    SlidePainter::Selection chosen;
    if (editing_) {
      chosen.shape = selected_;
      chosen.range = text_selection();
      chosen.color = focused() ? t.selection : t.dark;
      chosen.text_color = t.selection_text;
    }
    painter_.paint(painter.renderer(), deck_, s, painter.origin_x() + left, painter.origin_y() + top, shown_zoom_, editing_ ? &chosen : nullptr);
    const auto local = [&](const Rect2D& r) { return Rect2D{r.x - body.x, r.y - body.y, r.width, r.height}; };

    // What an empty placeholder is for, where its text will stand.
    for (uint32_t i = 0; i < s.shape_count(); ++i) {
      const Shape& shape = s.shape(i);
      if (shape.placeholder == Placeholder::None || !shape.text_empty() || (editing_ && shape.id == selected_)) continue;
      const Rect2D r = local(box_rect(shape.box));
      painter.focus_frame(r);
      painter.text_centered(r, hint_of(shape.placeholder), kHint);
    }

    // The selection: a frame and the handles to size the shape by; while its text is edited, a dotted frame and no handles.
    if (const Shape* shape = selected()) {
      const bool dragging = drag_ == Drag::Move || drag_ == Drag::Size;
      const Box& box = dragging ? drag_box_ : shape->box;
      const bool flip_h = drag_ == Drag::Size ? drag_flip_h_ : shape->flip_h, flip_v = drag_ == Drag::Size ? drag_flip_v_ : shape->flip_v;
      const Rect2D r = local(box_rect(box));
      if (editing_) {
        painter.focus_frame({r.x - 2, r.y - 2, r.width + 4, r.height + 4});
      } else {
        if (shape->kind == ShapeKind::Line) {
          const int32_t right = r.x + static_cast<int32_t>(r.width), bottom = r.y + static_cast<int32_t>(r.height);
          if (dragging) painter.line(flip_h ? right : r.x, flip_v ? bottom : r.y, flip_h ? r.x : right, flip_v ? r.y : bottom, kHint);
        } else {
          painter.outline({r.x - 1, r.y - 1, r.width + 2, r.height + 2}, kHint);
        }
        for (int32_t handle = 0; handle < kHandleCount; ++handle) {
          if (shape->kind == ShapeKind::Line && handle != kTopLeft && handle != kBottomRight) continue;
          const Rect2D h = local(handle_rect(*shape, box, flip_h, flip_v, handle));
          painter.fill(h, kHandleFill);
          painter.outline(h, kHandleEdge);
        }
      }
    } else if (focused() && drag_ != Drag::Create) {
      painter.focus_frame({sheet.x + 2, sheet.y + 2, sheet.width > 4 ? sheet.width - 4 : 0, sheet.height > 4 ? sheet.height - 4 : 0});
    }

    // The shape being drawn.
    if (drag_ == Drag::Create) {
      const Rect2D r = local(box_rect(drag_box_));
      const int32_t right = r.x + static_cast<int32_t>(r.width), bottom = r.y + static_cast<int32_t>(r.height);
      if (tool_ == SlideTool::Line) painter.line(drag_flip_h_ ? right : r.x, drag_flip_v_ ? bottom : r.y, drag_flip_h_ ? r.x : right, drag_flip_v_ ? r.y : bottom, kHint);
      else painter.outline(r, kHint);
    }

    if (editing_ && focused() && enabled() && caret_visible()) {
      const Rect2D caret = caret_rect();
      // (the caret is the colour of the text it stands in, so it shows on any fill)
      const wordprocessor::Document* doc = document();
      const uint32_t ink = doc ? (has_pending_ ? pending_style_ : doc->typing_style(caret_)).color : 0xFF000000;
      if (caret.height != 0) painter.fill(local(caret), ink | 0xFF000000u);
    }
  }
  painter.pop_frame();
}

// --- The mouse --------------------------------------------------------------------------------------------------------------------------

CursorShape SlideView::cursor_shape(int32_t x, int32_t y) const {
  if (!contains(body_rect(), x, y)) return CursorShape::Arrow;
  if (tool_ != SlideTool::Select) return CursorShape::Crosshair;
  if (drag_ == Drag::Move) return CursorShape::Move;
  if (editing_) return contains(shape_rect(selected_), x, y) ? CursorShape::IBeam : CursorShape::Arrow;
  const int32_t handle = drag_ == Drag::Size ? drag_handle_ : handle_at(x, y);
  if (handle != kNoHandle) {
    const Shape* shape = selected();
    if (shape && shape->kind == ShapeKind::Line) return CursorShape::Crosshair;
    constexpr CursorShape kShapes[kHandleCount] = {CursorShape::ResizeDiagonalDown, CursorShape::ResizeVertical,   CursorShape::ResizeDiagonalUp, CursorShape::ResizeHorizontal,
                                                   CursorShape::ResizeDiagonalDown, CursorShape::ResizeVertical,   CursorShape::ResizeDiagonalUp, CursorShape::ResizeHorizontal};
    return kShapes[static_cast<uint32_t>(handle) % kHandleCount];
  }
  return selected_ != 0 && shape_at(x, y) == selected_ ? CursorShape::Move : CursorShape::Arrow;
}

void SlideView::text_press(const MouseArgs& args) {
  const wordprocessor::Document* doc = document();
  if (!doc) return;
  const Position at = position_at(args.x, args.y);
  const uint64_t now = clock_ ? *clock_ : 0;
  click_count_ = clock_ && at == last_click_ && now - last_click_us_ <= kDoubleClickUs ? click_count_ + 1 : 1;
  last_click_ = at;
  last_click_us_ = now;
  if (click_count_ == 2) {
    const Range word = doc->word_at(at);
    if (!word.empty()) {
      anchor_ = word.start;
      move_caret(word.end, true);
      return;
    }
  } else if (click_count_ >= 3) {
    anchor_ = Position{at.paragraph, 0};
    move_caret(Position{at.paragraph, doc->paragraph(at.paragraph).size()}, true);
    click_count_ = 0;
    return;
  }
  drag_ = Drag::Text;
  move_caret(at, false);
}

void SlideView::on_mouse_down(const MouseArgs& args) {
  if (args.button != MouseButton::Left || slide_ >= deck_.slide_count() || !contains(body_rect(), args.x, args.y)) return;
  press_x_ = args.x;
  press_y_ = args.y;
  if (tool_ != SlideTool::Select) {
    end_text_edit();
    selected_ = 0;
    drag_ = Drag::Create;
    drag_box_ = Box{to_twips_x(args.x), to_twips_y(args.y), 0, 0};
    drag_flip_h_ = drag_flip_v_ = false;
    invalidate();
    return;
  }
  if (editing_ && contains(shape_rect(selected_), args.x, args.y)) return text_press(args);
  const int32_t handle = handle_at(args.x, args.y);
  if (handle != kNoHandle) {
    const Shape* shape = selected();
    drag_ = Drag::Size;
    drag_handle_ = handle;
    drag_start_ = drag_box_ = shape->box;
    drag_flip_h_ = shape->flip_h;
    drag_flip_v_ = shape->flip_v;
    return;
  }
  const uint32_t hit = shape_at(args.x, args.y);
  if (hit == 0) return drop_selection();
  const bool was_selected = hit == selected_ && !editing_;
  if (!was_selected) select_shape(hit);
  const Shape* shape = selected();
  if (!shape) return;
  drag_ = Drag::Pending;
  press_edits_ = was_selected && shape->has_text_body();
  drag_start_ = drag_box_ = shape->box;
}

// Where the drag has the shape now: the box being sized or drawn follows the pointer.
void SlideView::drag_to(int32_t x, int32_t y) {
  const int32_t px = to_twips_x(x), py = to_twips_y(y);
  const bool line = drag_ == Drag::Create ? tool_ == SlideTool::Line : (selected() && selected()->kind == ShapeKind::Line);
  if (drag_ == Drag::Create || line) {
    // Two points: the one that stays and the one under the pointer. (A line's start or its end stays.)
    int32_t fixed_x = to_twips_x(press_x_), fixed_y = to_twips_y(press_y_);
    bool moving_start = false;
    if (drag_ == Drag::Size) {
      const Shape* shape = selected();
      moving_start = drag_handle_ == kTopLeft;
      const int32_t left = drag_start_.x, right = drag_start_.x + static_cast<int32_t>(drag_start_.width);
      const int32_t top = drag_start_.y, bottom = drag_start_.y + static_cast<int32_t>(drag_start_.height);
      // (the end that stays: the line's end when its start is dragged, and the other way round)
      fixed_x = (moving_start != shape->flip_h) ? right : left;
      fixed_y = (moving_start != shape->flip_v) ? bottom : top;
    }
    const int32_t start_x = moving_start ? px : fixed_x, start_y = moving_start ? py : fixed_y;
    const int32_t end_x = moving_start ? fixed_x : px, end_y = moving_start ? fixed_y : py;
    drag_box_ = Box{start_x < end_x ? start_x : end_x, start_y < end_y ? start_y : end_y, static_cast<uint32_t>(absolute(end_x - start_x)), static_cast<uint32_t>(absolute(end_y - start_y))};
    drag_flip_h_ = line && start_x > end_x;
    drag_flip_v_ = line && start_y > end_y;
    return;
  }
  // An edge or a corner of a box: the edges the handle holds go to the pointer, and stop short of the edge across.
  const int32_t least = static_cast<int32_t>(Shape::kMinSize);
  int32_t left = drag_start_.x, top = drag_start_.y, right = left + static_cast<int32_t>(drag_start_.width), bottom = top + static_cast<int32_t>(drag_start_.height);
  const bool west = drag_handle_ == kTopLeft || drag_handle_ == kLeft || drag_handle_ == kBottomLeft, east = drag_handle_ == kTopRight || drag_handle_ == kRight || drag_handle_ == kBottomRight;
  const bool north = drag_handle_ == kTopLeft || drag_handle_ == kTop || drag_handle_ == kTopRight, south = drag_handle_ == kBottomLeft || drag_handle_ == kBottom || drag_handle_ == kBottomRight;
  if (west) left = px < right - least ? px : right - least;
  if (east) right = px > left + least ? px : left + least;
  if (north) top = py < bottom - least ? py : bottom - least;
  if (south) bottom = py > top + least ? py : top + least;
  // A picture sized by a corner keeps its proportions: the height follows the width.
  const Shape* shape = selected();
  if (shape && shape->kind == ShapeKind::Picture && (west || east) && (north || south) && drag_start_.width != 0) {
    const int64_t height = int64_t{right - left} * drag_start_.height / drag_start_.width;
    const int32_t tall = clamp(height, least, presentation::Deck::kMaxSide);
    if (north) top = bottom - tall;
    else bottom = top + tall;
  }
  drag_box_ = Box{left, top, static_cast<uint32_t>(right - left), static_cast<uint32_t>(bottom - top)};
}

void SlideView::on_mouse_move(const MouseArgs& args) {
  switch (drag_) {
    case Drag::None: return;
    case Drag::Pending:
      if (absolute(args.x - press_x_) <= kDragSlack && absolute(args.y - press_y_) <= kDragSlack) return;
      drag_ = Drag::Move;
      [[fallthrough]];
    case Drag::Move:
      drag_box_ = drag_start_;
      drag_box_.x += SlidePainter::to_twips(int64_t{args.x} - press_x_, shown_zoom_);
      drag_box_.y += SlidePainter::to_twips(int64_t{args.y} - press_y_, shown_zoom_);
      break;
    case Drag::Size:
    case Drag::Create: drag_to(args.x, args.y); break;
    case Drag::Text: {
      const Position at = position_at(args.x, args.y);
      if (!(at == caret_)) {
        move_caret(at, true);
        click_count_ = 0;   // (a drag is not the first half of a double click)
      }
      return;
    }
  }
  invalidate();
}

void SlideView::on_mouse_up(const MouseArgs& args) {
  const Drag drag = drag_;
  drag_ = Drag::None;
  switch (drag) {
    case Drag::Move: {
      const Shape* shape = selected();
      if (shape) commit_box(drag_box_, shape->flip_h, shape->flip_v);
      break;
    }
    case Drag::Size: commit_box(drag_box_, drag_flip_h_, drag_flip_v_); break;
    case Drag::Create: {
      const ShapeKind kind = tool_ == SlideTool::TextBox ? ShapeKind::TextBox : tool_ == SlideTool::Rectangle ? ShapeKind::Rectangle : tool_ == SlideTool::Ellipse ? ShapeKind::Ellipse : ShapeKind::Line;
      Box box = drag_box_;
      const bool clicked = absolute(args.x - press_x_) <= kDragSlack && absolute(args.y - press_y_) <= kDragSlack;
      if (clicked) {
        // A click: the usual size, with its middle where the click was.
        box = default_box(kind);
        box.x = to_twips_x(press_x_) - static_cast<int32_t>(box.width / 2);
        box.y = to_twips_y(press_y_) - static_cast<int32_t>(box.height / 2);
        drag_flip_h_ = drag_flip_v_ = false;
      } else if (kind != ShapeKind::Line) {
        box.width = box.width < Shape::kMinSize ? Shape::kMinSize : box.width;
        box.height = box.height < Shape::kMinSize ? Shape::kMinSize : box.height;
      }
      tool_ = SlideTool::Select;
      (void)add_shape(kind, box, drag_flip_h_, drag_flip_v_);
      moved();
      break;
    }
    case Drag::Pending:
      // A click on the shape that was selected already: into its text, where the click was.
      if (press_edits_ && begin_text_edit(false)) move_caret(position_at(args.x, args.y), false);
      break;
    default: break;
  }
  invalidate();
}

void SlideView::on_mouse_wheel(const MouseArgs& args) {
  if (args.wheel == 0) return;
  if (show_v_) {
    scroll_y_ += args.wheel > 0 ? -kWheelStep : kWheelStep;
    update_scroll_bars();
    invalidate();
    return;
  }
  // A slide that is all in view: the wheel goes to the slide before or after.
  const uint32_t count = deck_.slide_count();
  const uint32_t next = args.wheel > 0 ? (slide_ > 0 ? slide_ - 1 : 0) : (slide_ + 1 < count ? slide_ + 1 : slide_);
  if (next == slide_) return;
  show_slide(next);
  fire(slide_changed_);
}

void SlideView::on_focus_changed(bool) {
  deck_.break_typing();
  invalidate();
}

// --- The keyboard -----------------------------------------------------------------------------------------------------------------------

bool SlideView::on_key(const KeyArgs& args) {
  using namespace hardware;
  if (slide_ >= deck_.slide_count()) return false;
  const bool shift = (args.modifiers & modifier::kShift) != 0, ctrl = (args.modifiers & modifier::kControl) != 0;
  const bool alt = (args.modifiers & (modifier::kLeftAlt | modifier::kRightAlt)) != 0;
  if (drag_ != Drag::None && args.usage == key::kEscape) {   // Escape gives a drag up
    drag_ = Drag::None;
    invalidate();
    return true;
  }
  if (ctrl && !alt) {
    switch (args.usage) {
      case key::kA: select_all(); return true;
      case key::kA + 2: copy_selection(); return true;      // C
      case key::kA + 3: duplicate(); return true;           // D
      case key::kA + 21: paste(); return true;              // V
      case key::kA + 23: cut_selection(); return true;      // X
      case key::kA + 24: redo(); return true;               // Y
      case key::kA + 25:                                    // Z (with Shift: redo)
        if (shift) redo();
        else undo();
        return true;
      case 0x49: copy_selection(); return true;             // Ctrl+Insert
      default: break;
    }
  }
  if (args.usage == 0x49 && shift) {   // Shift+Insert
    paste();
    return true;
  }
  if (args.usage == 0x4B || args.usage == 0x4E) {   // Page Up, Page Down: the slide before, the slide after
    const uint32_t count = deck_.slide_count();
    const uint32_t next = args.usage == 0x4B ? (slide_ > 0 ? slide_ - 1 : 0) : (slide_ + 1 < count ? slide_ + 1 : slide_);
    if (next != slide_) {
      show_slide(next);
      fire(slide_changed_);
    }
    return true;
  }
  return editing_ ? text_key(args) : shape_key(args);
}

bool SlideView::shape_key(const KeyArgs& args) {
  using namespace hardware;
  const bool shift = (args.modifiers & modifier::kShift) != 0, ctrl = (args.modifiers & modifier::kControl) != 0;
  const bool alt = (args.modifiers & (modifier::kLeftAlt | modifier::kRightAlt)) != 0;
  const int32_t step = ctrl ? kFineNudge : kNudge;
  switch (args.usage) {
    case key::kTab:
      if (slide().shape_count() == 0) return false;
      cycle(shift ? -1 : 1);
      return true;
    case key::kEscape:
      if (tool_ != SlideTool::Select) {
        set_tool(SlideTool::Select);
        return true;
      }
      if (selected_ == 0) return false;
      drop_selection();
      return true;
    default: break;
  }
  if (selected_ == 0) return false;
  switch (args.usage) {
    case key::kLeft: nudge(-step, 0, shift); return true;
    case key::kRight: nudge(step, 0, shift); return true;
    case key::kUp: nudge(0, -step, shift); return true;
    case key::kDown: nudge(0, step, shift); return true;
    case key::kEnter:
    case key::kF1 + 1:   // F2
      return begin_text_edit(true);
    case key::kDelete:
      if (shift) cut_selection();
      else delete_shape();
      return true;
    case key::kBackspace: delete_shape(); return true;
    default: break;
  }
  // Typing goes into the selected shape's text, after what is there.
  const char c = args.character;
  if (c >= 32 && c < 127 && !ctrl && !alt && begin_text_edit(false)) {
    (void)edit_text(text_selection(), StringView(&c, 1), EditKind::Typing);
    return true;
  }
  return false;
}

bool SlideView::text_key(const KeyArgs& args) {
  using namespace hardware;
  const wordprocessor::Document* doc = document();
  if (!doc) [[unlikely]] {
    editing_ = false;
    return false;
  }
  const bool shift = (args.modifiers & modifier::kShift) != 0, ctrl = (args.modifiers & modifier::kControl) != 0;
  const bool alt = (args.modifiers & (modifier::kLeftAlt | modifier::kRightAlt)) != 0;
  if (ctrl && !alt) {
    switch (args.usage) {
      case key::kA + 1: toggle(TextStyle::kBold); return true;        // B
      case key::kA + 8: toggle(TextStyle::kItalic); return true;      // I
      case key::kA + 20: toggle(TextStyle::kUnderline); return true;  // U
      default: break;
    }
  }
  const Range chosen = text_selection();
  const bool has = has_text_selection();
  const SlidePainter::TextFrame frame = text_frame();
  const wordprocessor::DocumentLayout* layout = frame.layout && frame.layout->line_count() != 0 ? frame.layout : nullptr;
  switch (args.usage) {
    case key::kEscape: end_text_edit(); return true;
    case key::kLeft:
      if (ctrl) move_caret(doc->previous_word(caret_), shift);
      else if (has && !shift) move_caret(chosen.start, false);
      else move_caret(doc->previous_character(caret_), shift);
      return true;
    case key::kRight:
      if (ctrl) move_caret(doc->next_word(caret_), shift);
      else if (has && !shift) move_caret(chosen.end, false);
      else move_caret(doc->next_character(caret_), shift);
      return true;
    case key::kUp:
      // (with Ctrl: to the start of the paragraph, then of the one before)
      if (ctrl) move_caret(Position{caret_.offset == 0 && caret_.paragraph > 0 ? caret_.paragraph - 1 : caret_.paragraph, 0}, shift);
      else move_vertically(-1, shift);
      return true;
    case key::kDown:
      if (ctrl) move_caret(caret_.paragraph + 1 < doc->paragraph_count() ? Position{caret_.paragraph + 1, 0} : doc->end(), shift);
      else move_vertically(1, shift);
      return true;
    case 0x4A:   // Home
      if (ctrl) move_caret(doc->start(), shift);
      else if (layout) move_caret(Position{caret_.paragraph, layout->line(layout->placed(layout->line_of(caret_))).start}, shift);
      return true;
    case 0x4D:   // End
      if (ctrl) move_caret(doc->end(), shift);
      else if (layout) move_caret(layout->position_on_line(layout->line_of(caret_), INT32_MAX / 2), shift);
      return true;
    case key::kBackspace: erase_backwards(ctrl); return true;
    case key::kDelete:   // (with Shift: cut)
      if (shift) {
        cut_selection();
      } else if (has) {
        (void)edit_text(chosen, StringView(), EditKind::Other);
      } else {
        const Position to = ctrl ? doc->next_word(caret_) : doc->next_character(caret_);
        if (!(to == caret_)) (void)edit_text(Range{caret_, to}, StringView(), ctrl ? EditKind::Other : EditKind::Erasing);
      }
      return true;
    case key::kEnter: {
      if (shift) {
        (void)edit_text(chosen, wordprocessor::kLineBreak, EditKind::Typing);
        return true;
      }
      // Enter on an empty list item ends the list instead of adding another empty item.
      const wordprocessor::Paragraph& para = doc->paragraph(caret_.paragraph);
      if (!has && para.size() == 0 && para.style().list != ListKind::None) set_paragraph_style(paragraph_mask::kList, ParagraphStyle());
      else (void)edit_text(chosen, "\n", EditKind::Typing);
      return true;
    }
    case key::kTab: {
      // At the start of a list item Tab moves the item in; Shift+Tab moves a paragraph out. Elsewhere Tab types a tab.
      const bool at_start = !has && caret_.offset == 0;
      if (shift) {
        if (at_start) change_indent(-1);
      } else if (at_start && doc->paragraph(caret_.paragraph).style().list != ListKind::None) {
        change_indent(1);
      } else {
        (void)edit_text(chosen, "\t", EditKind::Typing);
      }
      return true;
    }
    default: break;
  }
  const char c = args.character;
  if (c >= 32 && c < 127 && !ctrl && !alt) {   // (Alt+letter is an access key, not typing)
    (void)edit_text(chosen, StringView(&c, 1), EditKind::Typing);
    return true;
  }
  return false;
}

void SlideView::describe(ControlDescription* out) const {
  out->is("slide");
  out->holds_number(int64_t{slide_} + 1);
  out->ranges(1, deck_.slide_count());
  if (slide_ >= deck_.slide_count()) return;
  static constexpr StringView kKinds[] = {"Text Box", "Rectangle", "Ellipse", "Line", "Picture"};
  const presentation::Slide& slide = deck_.slide(slide_);
  String text(allocator()), name(allocator());
  const Rect2D body = body_rect();
  for (uint32_t i = 0; i < slide.shape_count() && out->wants_more(); ++i) {
    const presentation::Shape& shape = slide.shape(i);
    const uint32_t kind = static_cast<uint32_t>(shape.kind);
    text.clear();
    if (shape.has_text_body() && !shape.text_empty()) (void)(shape.text.text(&name) && text.append(": ") && text.append(name));
    if (!name.assign(kind < sizeof(kKinds) / sizeof(kKinds[0]) ? kKinds[kind] : StringView("Shape")) || !name.append(" ") || !name.append_uint(uint64_t{i} + 1)) continue;
    if (ControlDescription::Part* p = out->add(name, intersect(shape_rect(shape.id), body), shape.id, text)) p->selected = shape.id == selected_;
  }
}

}  // namespace gui
