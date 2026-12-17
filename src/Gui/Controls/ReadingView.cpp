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
#include "Gui/Controls/ReadingView.hpp"

#include "Gui/ClipboardText.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace gui {

using wordprocessor::DocumentLayout;
using wordprocessor::Line;
using wordprocessor::PlacedLine;

namespace {
constexpr int32_t kWheelStep = 48, kLineStep = 24;
constexpr uint32_t kLeastTextTwips = 1440;   // the narrowest text DocumentLayout sets
// The layout's pages are only there to be stacked: as tall as it allows, so that there are few.
constexpr uint32_t kPageTwips = 69120;
}  // namespace

ReadingView::ReadingView(allocators::IAllocator& allocator, font::FontSet& fonts)
    : Control(allocator),
      document_(allocator),
      measurer_(allocator, fonts),
      layout_(allocator),
      painter_(allocator, measurer_),
      links_(allocator),
      page_tops_(allocator),
      vscroll_(allocator, Orientation::Vertical),
      context_(allocator),
      clipboard_fallback_(allocator) {
  vscroll_.set_step(kLineStep);
  vscroll_.on_value_changed(Handler::immediate(&ReadingView::scrolled, this));
  add(&vscroll_);
  copy_item_ = context_.add_item("Copy", {&ReadingView::run_copy, this}, "Ctrl+C");
  select_item_ = context_.add_item("Select All", {&ReadingView::run_select_all, this}, "Ctrl+A");
  context_.on_opening(Handler::immediate(&ReadingView::opening, this));
  set_context_menu(&context_);
}

// --- The text -----------------------------------------------------------------------------------------------------------------------------

wordprocessor::Document* ReadingView::begin() {
  links_.clear();
  caret_ = anchor_ = last_click_ = Position();
  current_ = 0;
  focused_link_ = pressed_link_ = kNone;
  dragging_ = false;
  layout_.forget();
  return document_.reset() == wordprocessor::Status::Ok ? &document_ : nullptr;
}

void ReadingView::show(ArrayView<const Range> links) {
  UiGuard lock(this);
  links_.clear();
  for (const Range& link : links) {
    // (a link that is not inside one paragraph of the text cannot be followed, but keeps its number)
    const bool sound = link.start.paragraph < document_.paragraph_count() && link.start.paragraph == link.end.paragraph && link.start.offset <= link.end.offset &&
                       link.end.offset <= document_.paragraph(link.start.paragraph).size();
    if (!links_.push_back(sound ? link : Range())) [[unlikely]] break;
  }
  scroll_ = 0;
  (void)sync();
  update_scroll_bar();
  invalidate();
}

void ReadingView::follow(uint32_t link) {
  UiGuard lock(this);
  if (link >= links_.count()) return;
  followed_ = link;
  fire(link_handler_);
}

bool ReadingView::sync() {
  if (document_.paragraph_count() == 0 && document_.reset() != wordprocessor::Status::Ok) [[unlikely]] return false;
  const int32_t width = static_cast<int32_t>(body_rect().width);
  const int32_t text_width = width - 2 * kMargin > 1 ? width - 2 * kMargin : 1;
  // A column too narrow for the zoom is set at the largest zoom that fits it.
  const uint32_t fitting = static_cast<uint32_t>(uint64_t{static_cast<uint32_t>(text_width)} * 1500 / kLeastTextTwips);
  layout_.set_zoom(zoom_ < fitting ? zoom_ : fitting);
  wordprocessor::PageSetup page;
  page.margin_left = page.margin_right = page.margin_top = page.margin_bottom = 0;
  page.width = static_cast<uint32_t>(uint64_t{static_cast<uint32_t>(text_width)} * 1500 / layout_.zoom());
  page.height = kPageTwips;
  layout_.set_page(page);
  if (!layout_.update(document_, measurer_)) [[unlikely]] return false;
  // How tall each page came out, and where the next one begins.
  page_tops_.clear();
  total_ = 0;
  for (uint32_t p = 0; p < layout_.page_count(); ++p) {
    if (!page_tops_.push_back(total_)) [[unlikely]] return false;
    const uint32_t end = layout_.first_line_of_page(p + 1);
    if (end == layout_.first_line_of_page(p)) continue;
    const PlacedLine& last = layout_.placed(end - 1);
    total_ += last.y + layout_.line(last).height;
  }
  laid_width_ = width;
  return true;
}

// --- Geometry -----------------------------------------------------------------------------------------------------------------------------

Rect2D ReadingView::body_rect() const {
  const int32_t w = static_cast<int32_t>(bounds_.width) - 2 * kBorder - ScrollBar::kThickness, h = static_cast<int32_t>(bounds_.height) - 2 * kBorder;
  return {kBorder, kBorder, static_cast<uint32_t>(w > 0 ? w : 0), static_cast<uint32_t>(h > 0 ? h : 0)};
}

int32_t ReadingView::text_left() const { return kBorder + kMargin; }

int32_t ReadingView::line_top(uint32_t line) const {
  const PlacedLine& placed = layout_.placed(line);
  return kMargin + (placed.page < page_tops_.count() ? page_tops_[placed.page] : 0) + placed.y;
}

// The first line whose bottom edge is below the top of the view.
uint32_t ReadingView::first_line_in_view() const {
  uint32_t low = 0, high = layout_.line_count();
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    if (line_top(middle) + layout_.line(layout_.placed(middle)).height <= scroll_) low = middle + 1;
    else high = middle;
  }
  return low;
}

ReadingView::Position ReadingView::position_at(int32_t x, int32_t y) const {
  const uint32_t count = layout_.line_count();
  if (count == 0) return Position();
  // The last line that begins at or above the point.
  const int32_t row = y - kBorder + scroll_;
  uint32_t low = 0, high = count;
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    if (line_top(middle) <= row) low = middle + 1;
    else high = middle;
  }
  return layout_.position_on_line(low ? low - 1 : 0, (x - text_left()) * 64);
}

bool ReadingView::link_span(uint32_t link, uint32_t line_index, int32_t* left, int32_t* right) const {
  const Range& range = links_[link];
  const PlacedLine& placed = layout_.placed(line_index);
  const Line& line = layout_.line(placed);
  if (placed.paragraph != range.start.paragraph) return false;
  const uint32_t from = range.start.offset > line.start ? range.start.offset : line.start;
  const uint32_t to = range.end.offset < line.end ? range.end.offset : line.end;
  if (from >= to) return false;
  int32_t low = INT32_MAX, high = INT32_MIN;
  if (layout_.is_bidirectional(placed.paragraph)) {
    for (uint32_t i = from; i < to; ++i) {
      const int32_t advance = layout_.advance_of(placed, i);
      if (advance <= 0) continue;
      const int32_t x = layout_.visual_x_of(placed, i);
      low = x < low ? x : low;
      high = x + advance > high ? x + advance : high;
    }
    if (low > high) return false;
  } else {
    low = layout_.x_of(placed, from);
    high = layout_.x_of(placed, to);
  }
  *left = low / 64;
  *right = (high + 63) / 64;
  return true;
}

uint32_t ReadingView::link_at(int32_t x, int32_t y) const {
  if (links_.count() == 0 || layout_.line_count() == 0 || !contains(body_rect(), x, y)) return kNone;
  const Position at = position_at(x, y);
  const uint32_t line_index = layout_.line_of(at);
  const int32_t top = line_top(line_index) - scroll_ + kBorder;
  if (y < top || y >= top + layout_.line(layout_.placed(line_index)).height) return kNone;
  // The links are in order: those about the position are the last one that begins at or before it, the one before that and the one after.
  uint32_t low = 0, high = static_cast<uint32_t>(links_.count());
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    if (links_[middle].start <= at) low = middle + 1;
    else high = middle;
  }
  const uint32_t first = low >= 2 ? low - 2 : 0;
  for (uint32_t i = first; i < links_.count() && i <= low; ++i) {
    int32_t left = 0, right = 0;
    if (link_span(i, line_index, &left, &right) && x >= text_left() + left && x < text_left() + right) return i;
  }
  return kNone;
}

Rect2D ReadingView::link_rect(uint32_t link) const {
  if (link >= links_.count() || links_[link].empty() || layout_.line_count() == 0) return Rect2D();
  const uint32_t first = layout_.line_of(links_[link].start);
  // (a position at the very end of a line may be counted to it: the link then begins on the next)
  for (uint32_t line = first; line < layout_.line_count() && line <= first + 1; ++line) {
    int32_t left = 0, right = 0;
    if (!link_span(link, line, &left, &right)) continue;
    return {text_left() + left, kBorder + line_top(line) - scroll_, static_cast<uint32_t>(right > left ? right - left : 0), static_cast<uint32_t>(layout_.line(layout_.placed(line)).height)};
  }
  return Rect2D();
}

Rect2D ReadingView::paragraph_rect(uint32_t paragraph) const {
  const uint32_t lines = layout_.line_count_of(paragraph);
  if (lines == 0) return Rect2D();
  const uint32_t first = layout_.first_line_of(paragraph), last = first + lines - 1;
  if (last >= layout_.line_count()) return Rect2D();
  const int32_t top = line_top(first), bottom = line_top(last) + layout_.line(layout_.placed(last)).height;
  return {kBorder, kBorder + top - scroll_, body_rect().width, static_cast<uint32_t>(bottom - top)};
}

void ReadingView::update_scroll_bar() {
  const int32_t page = static_cast<int32_t>(body_rect().height) > 0 ? static_cast<int32_t>(body_rect().height) : 1;
  const int32_t all = total_ + 2 * kMargin, most = all > page ? all - page : 0;
  scroll_ = scroll_ < 0 ? 0 : scroll_ > most ? most : scroll_;
  syncing_ = true;
  vscroll_.set_metrics(all, page);
  vscroll_.set_value(scroll_);
  syncing_ = false;
}

void ReadingView::scroll_to(int32_t y) {
  scroll_ = y;
  update_scroll_bar();
  invalidate();
}

// Brings the rows [top, bottom) of the text into view.
void ReadingView::reveal(int32_t top, int32_t bottom, bool near_top) {
  const int32_t height = static_cast<int32_t>(body_rect().height);
  if (top >= scroll_ && bottom <= scroll_ + height) return;
  if (near_top) scroll_to(top - height / 4);
  else if (top < scroll_ || bottom - top > height) scroll_to(top - kMargin);
  else scroll_to(bottom + kMargin - height);
}

void ReadingView::scrolled(void* self, Control&) {
  auto* view = static_cast<ReadingView*>(self);
  if (view->syncing_) return;
  view->scroll_ = view->vscroll_.value();
  view->invalidate();
}

void ReadingView::layout() {
  const int32_t width = static_cast<int32_t>(body_rect().width);
  if (width != laid_width_) {
    // The text is set anew: what was at the top of the view stays there.
    const uint32_t top = laid_width_ > 0 && layout_.line_count() ? first_line_in_view() : kNone;
    const bool known = top != kNone && top < layout_.line_count() && scroll_ > 0;
    const Position at = known ? Position{layout_.placed(top).paragraph, layout_.line(layout_.placed(top)).start} : Position();
    if (sync() && known && layout_.line_count()) scroll_ = line_top(layout_.line_of(document_.clamp(at)));
  } else {
    (void)sync();
  }
  const int32_t h = static_cast<int32_t>(bounds_.height) - 2 * kBorder;
  place(vscroll_, {static_cast<int32_t>(bounds_.width) - kBorder - ScrollBar::kThickness, kBorder, static_cast<uint32_t>(ScrollBar::kThickness), static_cast<uint32_t>(h > 0 ? h : 0)});
  update_scroll_bar();
  Control::layout();
}

void ReadingView::set_zoom(uint32_t percent) {
  UiGuard lock(this);
  const uint32_t checked = percent < DocumentLayout::kMinZoom ? DocumentLayout::kMinZoom : percent > DocumentLayout::kMaxZoom ? DocumentLayout::kMaxZoom : percent;
  if (checked == zoom_) return;
  const bool known = layout_.line_count() != 0 && scroll_ > 0;
  const uint32_t top = known ? first_line_in_view() : 0;
  const Position at = known && top < layout_.line_count() ? Position{layout_.placed(top).paragraph, layout_.line(layout_.placed(top)).start} : Position();
  zoom_ = checked;
  if (sync() && known && layout_.line_count()) scroll_ = line_top(layout_.line_of(document_.clamp(at)));
  update_scroll_bar();
  invalidate();
}

// --- Painting -----------------------------------------------------------------------------------------------------------------------------

void ReadingView::paint(Painter& painter) {
  const Theme& t = painter.theme();
  const Rect2D all{0, 0, bounds_.width, bounds_.height};
  painter.fill(all, t.field);
  painter.bevel(all, true);
  if (!sync()) [[unlikely]] return;
  painter.push_frame(body_rect());
  if (!painter.clip_empty()) {
    const Rect2D clip = painter.clip_rect();
    const int32_t origin_x = painter.origin_x(), origin_y = painter.origin_y(), height = static_cast<int32_t>(body_rect().height);
    // The current paragraph is marked by a bar beside it: a shape, so that it does not rest on colour alone.
    if (cursor_on_ && current_ < document_.paragraph_count()) {
      const Rect2D box = paragraph_rect(current_);
      painter.fill({2, box.y - kBorder, static_cast<uint32_t>(kMark), box.height}, focused() ? t.selection : t.shadow);
    }
    wordprocessor::PagePainter::Selection selected;
    selected.range = selection();
    selected.color = focused() ? t.selection : t.dark;
    selected.text_color = t.selection_text;
    for (uint32_t page = 0; page < page_tops_.count(); ++page) {
      const int32_t top = kMargin + page_tops_[page] - scroll_;
      const int32_t bottom = kMargin + (page + 1 < page_tops_.count() ? page_tops_[page + 1] : total_) - scroll_;
      if (bottom <= 0) continue;
      if (top >= height) break;
      painter_.paint(painter.renderer(), document_, layout_, page, origin_x + kMargin, origin_y + top, clip.y, clip.y + static_cast<int32_t>(clip.height), selected);
    }
    if (focused() && focused_link_ < links_.count()) {
      Rect2D box = link_rect(focused_link_);
      box.x -= kBorder + 1;
      box.y -= kBorder;
      box.width += 2;
      if (box.width > 2) painter.focus_frame(box);
    }
  }
  painter.pop_frame();
}

// --- The current paragraph, the links and the selection -------------------------------------------------------------------------------------

void ReadingView::set_current_paragraph(uint32_t paragraph) {
  UiGuard lock(this);
  if (!sync() || paragraph >= document_.paragraph_count()) return;
  current_ = paragraph;
  const Rect2D box = paragraph_rect(paragraph);
  const int32_t top = box.y - kBorder + scroll_;
  reveal(top, top + static_cast<int32_t>(box.height), true);
  invalidate();
}

// The user's choice of another paragraph. False if there is none such.
bool ReadingView::choose_paragraph(uint32_t paragraph) {
  if (paragraph >= document_.paragraph_count()) return false;
  if (paragraph == current_) return true;
  current_ = paragraph;
  invalidate();
  fire(paragraph_handler_);
  return true;
}

void ReadingView::focus_link(int32_t step) {
  if (links_.count() == 0) return;
  const uint32_t count = static_cast<uint32_t>(links_.count());
  uint32_t next = kNone;
  const Rect2D body = body_rect();
  const bool framed_in_view = focused_link_ < count && intersect(link_rect(focused_link_), body).height != 0;
  if (framed_in_view) {
    next = step > 0 ? (focused_link_ + 1 < count ? focused_link_ + 1 : focused_link_) : (focused_link_ > 0 ? focused_link_ - 1 : 0);
  } else {
    // None is framed here: the first link (or, going back, the last one) of what is in view, else the nearest one that way.
    const Position top = position_at(text_left(), kBorder), bottom = position_at(INT32_MAX / 128, kBorder + static_cast<int32_t>(body.height) - 1);
    if (step > 0) {
      for (uint32_t i = 0; i < count && next == kNone; ++i)
        if (top <= links_[i].start) next = i;
    } else {
      for (uint32_t i = count; i-- > 0 && next == kNone;)
        if (links_[i].start <= bottom) next = i;
    }
  }
  if (next == kNone) return;
  focused_link_ = next;
  const Rect2D box = link_rect(next);
  const int32_t row = box.y - kBorder + scroll_;
  reveal(row, row + static_cast<int32_t>(box.height), false);
  invalidate();
}

void ReadingView::select(Range range) {
  UiGuard lock(this);
  anchor_ = document_.clamp(range.start);
  caret_ = document_.clamp(range.end);
  invalidate();
}

void ReadingView::select_all() {
  UiGuard lock(this);
  select(Range{document_.start(), document_.end()});
}

void ReadingView::clear_selection() {
  UiGuard lock(this);
  anchor_ = caret_;
  invalidate();
}

bool ReadingView::selected_text(String* out) const {
  UiGuard lock(this);
  out->clear();
  return has_selection() && document_.text_of(selection(), out);
}

bool ReadingView::copy() {
  UiGuard lock(this);
  if (!can_copy()) return false;
  String text(allocator());
  if (has_selection()) {
    if (!document_.text_of(selection(), &text)) [[unlikely]] return false;
  } else if (current_ >= document_.paragraph_count() || !text.assign(document_.paragraph(current_).text())) {
    return false;
  }
  return clipboard_put_text(clipboard(), &clipboard_fallback_, text.view());
}

// Shift with a key that moves: the selection's end goes to `to`.
void ReadingView::extend(Position to) {
  caret_ = document_.clamp(to);
  if (layout_.line_count()) {
    const uint32_t line = layout_.line_of(caret_);
    reveal(line_top(line), line_top(line) + layout_.line(layout_.placed(line)).height, false);
  }
  invalidate();
}

// --- Input --------------------------------------------------------------------------------------------------------------------------------

void ReadingView::on_mouse_down(const MouseArgs& args) {
  if (args.button != MouseButton::Left || !contains(body_rect(), args.x, args.y) || !sync()) return;
  const Position at = position_at(args.x, args.y);
  const uint64_t now = clock_ ? *clock_ : 0;
  const bool again = clock_ && at == last_click_ && now - last_click_us_ <= kDoubleClickUs;
  last_click_ = at;
  last_click_us_ = now;
  pressed_link_ = link_at(args.x, args.y);
  if (pressed_link_ != kNone) focused_link_ = pressed_link_;
  if (again && pressed_link_ == kNone) {
    const Range word = document_.word_at(at);
    if (!word.empty()) {
      select(word);
      return;
    }
  }
  caret_ = anchor_ = at;
  dragging_ = true;
  invalidate();
}

void ReadingView::on_mouse_move(const MouseArgs& args) {
  if (!dragging_ || !sync()) return;
  // (dragged past an edge, the text follows)
  const Rect2D body = body_rect();
  if (args.y < body.y) scroll_to(scroll_ - kLineStep);
  else if (args.y >= body.y + static_cast<int32_t>(body.height)) scroll_to(scroll_ + kLineStep);
  const Position at = position_at(args.x, args.y);
  if (at == caret_) return;
  caret_ = at;
  invalidate();
}

void ReadingView::on_mouse_up(const MouseArgs& args) {
  if (!dragging_) return;
  dragging_ = false;
  const uint32_t pressed = pressed_link_;
  pressed_link_ = kNone;
  if (has_selection()) return;   // (a drag, not a click)
  if (pressed != kNone) {
    if (link_at(args.x, args.y) == pressed) follow(pressed);
    return;
  }
  focused_link_ = kNone;
  if (cursor_on_) (void)choose_paragraph(caret_.paragraph);
}

void ReadingView::on_mouse_wheel(const MouseArgs& args) { scroll_to(scroll_ + (args.wheel > 0 ? -kWheelStep : args.wheel < 0 ? kWheelStep : 0)); }

CursorShape ReadingView::cursor_shape(int32_t x, int32_t y) const {
  if (!contains(body_rect(), x, y)) return CursorShape::Arrow;
  return !(dragging_ && has_selection()) && link_at(x, y) != kNone ? CursorShape::Hand : CursorShape::IBeam;
}

bool ReadingView::on_key(const KeyArgs& args) {
  using namespace hardware;
  constexpr uint8_t kHome = 0x4A, kPageUp = 0x4B, kEnd = 0x4D, kPageDown = 0x4E, kInsert = 0x49;
  if (!sync()) [[unlikely]] return false;
  const bool shift = (args.modifiers & modifier::kShift) != 0, ctrl = (args.modifiers & modifier::kControl) != 0;
  if (args.modifiers & (modifier::kLeftAlt | modifier::kRightAlt)) return false;
  if (ctrl) {
    switch (args.usage) {
      case key::kA: select_all(); return true;
      case key::kA + 2:
        if (args.modifiers & modifier::kShift) break;   // (the application's)
        copy();
        return true;
      case kInsert: copy(); return true;
      default: break;
    }
  }
  const int32_t screen = static_cast<int32_t>(body_rect().height) > 2 * kLineStep ? static_cast<int32_t>(body_rect().height) - kLineStep : kLineStep;
  if (shift) {
    if (layout_.line_count() == 0) return false;
    const uint32_t line = layout_.line_of(caret_);
    const int32_t x = layout_.x_of(layout_.placed(line), caret_.offset);
    switch (args.usage) {
      case key::kLeft: extend(ctrl ? document_.previous_word(caret_) : document_.previous_character(caret_)); return true;
      case key::kRight: extend(ctrl ? document_.next_word(caret_) : document_.next_character(caret_)); return true;
      case key::kUp: extend(line ? layout_.position_on_line(line - 1, x) : document_.start()); return true;
      case key::kDown: extend(line + 1 < layout_.line_count() ? layout_.position_on_line(line + 1, x) : document_.end()); return true;
      case kHome: extend(ctrl ? document_.start() : Position{caret_.paragraph, layout_.line(layout_.placed(line)).start}); return true;
      case kEnd: extend(ctrl ? document_.end() : layout_.position_on_line(line, INT32_MAX / 2)); return true;
      case key::kSpace: scroll_to(scroll_ - screen); return true;
      default: return false;
    }
  }
  if (ctrl && args.usage != kHome && args.usage != kEnd) return false;
  switch (args.usage) {
    case key::kUp:
    case key::kDown: {
      const bool down = args.usage == key::kDown;
      if (!cursor_on_) {
        scroll_to(scroll_ + (down ? kLineStep : -kLineStep));
        return true;
      }
      if (!down && current_ == 0) {
        scroll_to(0);
        return true;
      }
      if (!choose_paragraph(down ? current_ + 1 : current_ - 1)) return true;
      caret_ = anchor_ = Position{current_, 0};
      const Rect2D box = paragraph_rect(current_);
      const int32_t top = box.y - kBorder + scroll_;
      reveal(top, top + static_cast<int32_t>(box.height), false);
      return true;
    }
    case key::kLeft: focus_link(-1); return true;
    case key::kRight: focus_link(1); return true;
    case kPageUp: scroll_to(scroll_ - screen); return true;
    case kPageDown:
    case key::kSpace: scroll_to(scroll_ + screen); return true;
    case kHome: scroll_to(0); return true;
    case kEnd: scroll_to(total_ + 2 * kMargin); return true;
    case key::kEnter:
    case key::kKeypadEnter:
      if (focused_link_ >= links_.count()) return false;
      follow(focused_link_);
      return true;
    case key::kEscape:
      if (!has_selection() && focused_link_ == kNone) return false;
      focused_link_ = kNone;
      clear_selection();
      return true;
    default: return false;
  }
}

// A right click on a place makes it the one the menu is about.
void ReadingView::prepare_context_menu(int32_t x, int32_t y) {
  if (x < 0 || y < 0 || !sync()) return;
  const Position at = position_at(x, y);
  const Range selected = selection();
  if (has_selection() && selected.start <= at && at <= selected.end) return;
  caret_ = anchor_ = at;
  if (cursor_on_) (void)choose_paragraph(at.paragraph);
  invalidate();
}

void ReadingView::opening(void* self, Control& sender) {
  auto* view = static_cast<ReadingView*>(self);
  if (view->copy_item_) view->copy_item_->set_enabled(view->can_copy());
  if (view->select_item_) view->select_item_->set_enabled(view->document_.byte_count() != 0);
  if (view->menu_handler_) view->menu_handler_(sender);
}

// --- What it says -------------------------------------------------------------------------------------------------------------------------

void ReadingView::describe(ControlDescription* out) const {
  out->is("document");
  out->read_only = true;
  String text(allocator());
  if (document_.text(&text)) out->holds(text);
  const Rect2D body = body_rect();
  for (uint32_t i = 0; i < links_.count() && out->wants_more(); ++i) {
    const Range& link = links_[i];
    if (link.empty()) continue;
    const StringView shown = document_.paragraph(link.start.paragraph).text().substr(link.start.offset, link.end.offset - link.start.offset);
    if (ControlDescription::Part* part = out->add(shown.trimmed(), intersect(link_rect(i), body), i)) part->selected = i == focused_link_;
  }
}

void ReadingView::reveal_part(uint32_t key) {
  if (key >= links_.count() || !sync()) return;
  const Rect2D box = link_rect(key);
  const int32_t row = box.y - kBorder + scroll_;
  reveal(row, row + static_cast<int32_t>(box.height), false);
}

}  // namespace gui
