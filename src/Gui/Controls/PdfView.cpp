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

#include "Gui/Controls/PdfView.hpp"

#include "Graphics/DeviceScale.hpp"
#include "Gui/ClipboardText.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace gui {

using document::pdf::Action;
using document::pdf::Destination;
using document::pdf::Link;
using document::pdf::PageText;
using document::xps::IRect;

namespace {

constexpr uint32_t kPaper = 0xFFFFFFFF;                  // a page that is not drawn yet (what the pages are printed on, whatever the theme)
constexpr int32_t kLineStep = 40;
constexpr int64_t kWholePixels = 10'000'000;             // pages up to this size are drawn whole
constexpr double kMostPoints = 1e7;
constexpr bool kStretchedFirst[] = {false, true};
constexpr double kZooms[] = {10, 25, 33, 50, 67, 75, 90, 100, 110, 125, 150, 175, 200, 250, 300, 400, 500, 600, 800};

int32_t nearest(double v) { return v >= 2e9 ? 2000000000 : v <= -2e9 ? -2000000000 : static_cast<int32_t>(v < 0 ? v - 0.5 : v + 0.5); }
int64_t nearest_row(double v) { return v >= 9e15 ? 9000000000000000 : static_cast<int64_t>(v < 0 ? v - 0.5 : v + 0.5); }
int32_t floor_of(double v) {
  const int32_t n = nearest(v);
  return n - (n > v);
}
int32_t ceiling_of(double v) {
  const int32_t n = nearest(v);
  return n + (n < v);
}
int32_t clamped(int64_t v, int64_t low, int64_t high) { return static_cast<int32_t>(v < low ? low : v > high ? high : v); }

}  // namespace

PdfView::PdfView(allocators::IAllocator& allocator)
    : Control(allocator), pages_(allocator), tops_(allocator), back_(allocator), forward_(allocator), followed_(allocator), pointed_(allocator), hint_(allocator), clipboard_fallback_(allocator),
      vscroll_(allocator, Orientation::Vertical), hscroll_(allocator, Orientation::Horizontal), context_(allocator) {
  pages_.on_changed(&PdfView::pages_changed, this);
  vscroll_.on_value_changed(Handler::immediate(&PdfView::scrolled, this));
  hscroll_.set_step(kLineStep);
  hscroll_.on_value_changed(Handler::immediate(&PdfView::scrolled_sideways, this));
  hscroll_.set_visible(false);
  add(&vscroll_);
  add(&hscroll_);
  copy_item_ = context_.add_item("Copy", {&PdfView::run_copy, this});
  select_item_ = context_.add_item("Select All", {&PdfView::run_select_all, this});
  context_.on_opening(Handler::immediate(&PdfView::opening, this));
  set_context_menu(&context_);
}

// (on the document's thread)
void PdfView::pages_changed(void* self, uint32_t what) {
  auto* view = static_cast<PdfView*>(self);
  view->invalidate();
  if (what & (PdfPages::kState | PdfPages::kFound | PdfPages::kCopied)) view->fire(view->changed_);
}

bool PdfView::load() {
  const PdfPages::Status status = pages_.status();
  SharedPointer<const PdfPages::Info> now = status.state == PdfPages::State::Ready ? pages_.info() : SharedPointer<const PdfPages::Info>();
  if (status.serial == serial_ && now.get() == info_.get()) return false;
  serial_ = status.serial;
  info_ = now;
  tops_.clear();
  widest_ = tallest_ = 0;
  anchor_ = caret_ = TextPlace();
  framed_ = pressed_ = LinkAt();
  back_.clear();
  forward_.clear();
  pointed_.clear();
  dragging_ = false;
  scroll_y_ = 0;
  scroll_x_ = 0;
  landed_at_ = -1;
  found_serial_ = pages_.found().serial;
  if (!info_) return true;
  double top = 0;
  bool good = tops_.reserve(info_->sizes.count() + 1) && tops_.push_back(0);
  for (const PdfPages::PageSize& size : info_->sizes) {
    const double w = size.width > 1 ? size.width : 1, h = size.height > 1 ? size.height : 1;
    widest_ = w > widest_ ? w : widest_;
    tallest_ = h > tallest_ ? h : tallest_;
    top += h < kMostPoints ? h : kMostPoints;
    good = good && tops_.push_back(top);
  }
  if (!good) [[unlikely]] {
    info_ = nullptr;
    tops_.clear();
  }
  fit_zoom();
  return true;
}

void PdfView::update() {
  UiGuard lock(this);
  if (load()) {
    update_scroll_bars();
    invalidate();
  }
  const PdfPages::Found found = pages_.found();
  if (found.serial != found_serial_ && !found.running) {
    found_serial_ = found.serial;
    if (found.found && found.page < page_count()) {
      anchor_ = TextPlace{found.page, found.first};
      caret_ = TextPlace{found.page, found.last};
      const Rect2D there = box_rect(found.page, found.box);
      if (intersect(there, body_rect()).height < there.height) {
        remember();
        reveal(found.page, found.box, /*in_middle=*/true);
      }
      invalidate();
    }
  }
  String text(allocator());
  bool whole = true;
  if (pages_.take_copied(&text, &whole)) {
    (void)clipboard_put_text(clipboard(), &clipboard_fallback_, text);
    copy_cut_ = !whole;
  }
}

// --- Geometry -----------------------------------------------------------------------------------------------------------------------------

Rect2D PdfView::body_rect() const {
  const int32_t w = static_cast<int32_t>(bounds_.width) - 2 * kBorder - ScrollBar::kThickness, h = static_cast<int32_t>(bounds_.height) - 2 * kBorder - (show_h_ ? ScrollBar::kThickness : 0);
  return {kBorder, kBorder, static_cast<uint32_t>(w > 0 ? w : 0), static_cast<uint32_t>(h > 0 ? h : 0)};
}

// Of the monitor the view is on.
uint32_t PdfView::scale_percent() const {
  const Window* w = window();
  if (!w) return 100;
  const Point o = window_origin();
  const uint32_t here = w->scale_at(o.x + static_cast<int32_t>(bounds_.width / 2), o.y + static_cast<int32_t>(bounds_.height / 2));
  return here ? here : 100;
}

int64_t PdfView::page_top(uint32_t page) const {
  return page < tops_.count() ? nearest_row(tops_[page] * units()) + int64_t{kGap} * (int64_t{page} + 1) : 0;
}

int32_t PdfView::page_width(uint32_t page) const {
  const int32_t w = page < page_count() ? nearest(info_->sizes[page].width * units()) : 0;
  return w > 1 ? w : 1;
}

int32_t PdfView::page_height(uint32_t page) const {
  if (page >= page_count()) return 1;
  const int64_t h = page_top(page + 1) - kGap - page_top(page);
  return clamped(h, 1, INT32_MAX);
}

int64_t PdfView::total_height() const { return page_count() ? page_top(page_count()) : 0; }
int32_t PdfView::total_width() const { return nearest(widest_ * units()) + 2 * kGap; }

int32_t PdfView::page_left(uint32_t page) const {
  const int32_t body = static_cast<int32_t>(body_rect().width), all = total_width() > body ? total_width() : body;
  return (all - page_width(page)) / 2 - scroll_x_;
}

uint32_t PdfView::page_at_row(int64_t row) const {
  uint32_t low = 0, high = page_count();
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    if (page_top(middle) <= row) low = middle + 1;
    else high = middle;
  }
  return low ? low - 1 : 0;
}

Rect2D PdfView::page_rect(uint32_t page) const {
  if (page >= page_count()) return {};
  return {kBorder + page_left(page), clamped(kBorder + page_top(page) - scroll_y_, INT32_MIN / 2, INT32_MAX / 2), static_cast<uint32_t>(page_width(page)), static_cast<uint32_t>(page_height(page))};
}

Rect2D PdfView::box_rect(uint32_t page, const Box& box) const {
  const Rect2D sheet = page_rect(page);
  const double k = units();
  const int32_t x0 = floor_of(box.x0 * k), y0 = floor_of(box.y0 * k), x1 = ceiling_of(box.x1 * k), y1 = ceiling_of(box.y1 * k);
  return {sheet.x + x0, sheet.y + y0, static_cast<uint32_t>(x1 > x0 ? x1 - x0 : 0), static_cast<uint32_t>(y1 > y0 ? y1 - y0 : 0)};
}

PdfView::Spot PdfView::spot_at(int32_t x, int32_t y) const {
  Spot spot;
  if (page_count() == 0) return spot;
  const int64_t row = scroll_y_ + y - kBorder;
  spot.page = page_at_row(row);
  spot.x = (x - kBorder - page_left(spot.page)) / units();
  spot.y = static_cast<double>(row - page_top(spot.page)) / units();
  return spot;
}

uint32_t PdfView::current_page() const {
  const uint32_t pages = page_count();
  if (pages == 0) return 0;
  if (landed_at_ == scroll_y_ && landed_page_ < pages) return landed_page_;
  // The one that fills most of the view.
  const int64_t bottom = scroll_y_ + body_rect().height;
  uint32_t best = page_at_row(scroll_y_);
  int64_t most = -1;
  for (uint32_t p = best; p < pages && page_top(p) < bottom; ++p) {
    const int64_t from = page_top(p) > scroll_y_ ? page_top(p) : scroll_y_, to = page_top(p) + page_height(p) < bottom ? page_top(p) + page_height(p) : bottom;
    if (to - from <= most) continue;
    most = to - from;
    best = p;
  }
  return best;
}

void PdfView::update_scroll_bars() {
  const int32_t wide = total_width();
  const int32_t room = static_cast<int32_t>(bounds_.width) - 2 * kBorder - ScrollBar::kThickness;
  show_h_ = page_count() != 0 && fit_ == Fit::None && wide > room;
  const Rect2D body = body_rect();
  const int32_t w = static_cast<int32_t>(body.width), h = static_cast<int32_t>(body.height) > 0 ? static_cast<int32_t>(body.height) : 1;
  const int64_t all = total_height(), most = all > h ? all - h : 0;
  scroll_y_ = scroll_y_ < 0 ? 0 : scroll_y_ > most ? most : scroll_y_;
  scroll_x_ = clamped(scroll_x_, 0, show_h_ ? wide - w : 0);
  // (a very long document is counted in steps of several rows)
  bar_shift_ = 0;
  while ((all >> bar_shift_) > (1 << 30)) ++bar_shift_;
  syncing_ = true;
  vscroll_.set_step(kLineStep >> bar_shift_);
  vscroll_.set_metrics(static_cast<int32_t>(all >> bar_shift_), (h >> bar_shift_) > 0 ? h >> bar_shift_ : 1);
  vscroll_.set_value(static_cast<int32_t>(scroll_y_ >> bar_shift_));
  hscroll_.set_metrics(wide, w > 0 ? w : 1);
  hscroll_.set_value(scroll_x_);
  if (hscroll_.visible() != show_h_) hscroll_.set_visible(show_h_);
  syncing_ = false;
}

void PdfView::scrolled(void* self, Control&) {
  auto* view = static_cast<PdfView*>(self);
  if (!view->syncing_) view->scroll_to(int64_t{view->vscroll_.value()} << view->bar_shift_);
}

void PdfView::scrolled_sideways(void* self, Control&) {
  auto* view = static_cast<PdfView*>(self);
  if (view->syncing_) return;
  view->scroll_x_ = view->hscroll_.value();
  view->invalidate();
}

void PdfView::scroll_to(int64_t y) {
  UiGuard lock(this);
  scroll_y_ = y;
  update_scroll_bars();
  invalidate();
}

// Brings a place on a page into view.
void PdfView::reveal(uint32_t page, const Box& box, bool in_middle) {
  const Rect2D body = body_rect();
  Rect2D there = box_rect(page, box);
  const int32_t bh = static_cast<int32_t>(body.height), bw = static_cast<int32_t>(body.width), th = static_cast<int32_t>(there.height), tw = static_cast<int32_t>(there.width);
  const int64_t row = page_top(page) + nearest_row(box.y0 * units());
  if (there.y < body.y || there.y + th > body.y + bh) {
    const bool above = row < scroll_y_;
    scroll_y_ = in_middle ? row - (bh - th) / 3 : above || th > bh ? row - kGap : row + th + kGap - bh;
  }
  if (there.x < body.x) scroll_x_ += there.x - body.x - kGap;
  else if (there.x + tw > body.x + bw) scroll_x_ += tw > bw ? there.x - body.x : there.x + tw - body.x - bw + kGap;
  update_scroll_bars();
  invalidate();
}

// --- Zoom ---------------------------------------------------------------------------------------------------------------------------------

void PdfView::fit_zoom() {
  if (fit_ == Fit::None || page_count() == 0) return;
  const double to_percent = 72.0 * 100 / 96;
  const int32_t w = static_cast<int32_t>(bounds_.width) - 2 * kBorder - ScrollBar::kThickness - 2 * kGap, h = static_cast<int32_t>(bounds_.height) - 2 * kBorder - 2 * kGap;
  double percent = (w > 1 ? w : 1) * to_percent / widest_;
  if (fit_ == Fit::Page) {
    const double tall = (h > 1 ? h : 1) * to_percent / tallest_;
    percent = tall < percent ? tall : percent;
  }
  percent = percent < kLeastZoom ? kLeastZoom : percent > kMostZoom ? kMostZoom : percent;
  apply_zoom(percent, 0);
}

void PdfView::apply_zoom(double percent, int32_t at_row) {
  if (percent == zoom_) return;
  const bool landed = landed_at_ == scroll_y_;
  const Spot spot = spot_at(0, kBorder + at_row);
  const int64_t over = page_count() ? scroll_y_ + at_row - page_top(spot.page) : 0;      // (above a page there is the gap, which does not grow)
  const int32_t before = total_width();
  const int32_t half = static_cast<int32_t>(body_rect().width) / 2;
  const double middle = before > 0 ? static_cast<double>(scroll_x_ + half) / before : 0.5;
  zoom_ = percent;
  if (page_count()) scroll_y_ = page_top(spot.page) + (over < 0 ? over : nearest_row(spot.y * units())) - at_row;
  scroll_x_ = nearest(middle * total_width()) - half;
  update_scroll_bars();
  if (landed && at_row == 0) landed_at_ = scroll_y_;
  invalidate();
}

void PdfView::set_fit(Fit fit) {
  UiGuard lock(this);
  if (fit_ == fit) return;
  fit_ = fit;
  const uint32_t page = current_page();
  fit_zoom();
  if (fit == Fit::Page && page_count()) (void)go_to_page(page, /*remember=*/false);      // (the whole page is what was asked for)
  update_scroll_bars();
  invalidate();
  fire(changed_);
}

void PdfView::set_zoom(double percent) {
  UiGuard lock(this);
  fit_ = Fit::None;
  apply_zoom(percent < kLeastZoom ? kLeastZoom : percent > kMostZoom ? kMostZoom : percent, static_cast<int32_t>(body_rect().height) / 3);
  update_scroll_bars();
  invalidate();
  fire(changed_);
}

void PdfView::zoom_step(int32_t steps) {
  UiGuard lock(this);
  double next = zoom_;
  for (; steps > 0; --steps) {
    double above = next;
    for (const double z : kZooms)
      if (z > next + 0.5 && above == next) above = z;
    next = above;
  }
  for (; steps < 0; ++steps) {
    double below = next;
    for (const double z : kZooms)
      if (z < next - 0.5) below = z;
    next = below;
  }
  set_zoom(next);
}

// --- Going places -------------------------------------------------------------------------------------------------------------------------

bool PdfView::page_name(uint32_t page, String* out) const {
  out->clear();
  if (page >= page_count()) return false;
  if (page < info_->labels.count() && !info_->labels[page].empty()) return out->append(info_->labels[page]);
  return out->append_uint(uint64_t{page} + 1);
}

uint32_t PdfView::page_named(StringView name) const {
  name = name.trimmed();
  if (!info_ || name.empty()) return kNone;
  for (uint64_t p = 0; p < info_->labels.count(); ++p)
    if (info_->labels[p].view().equals_ignore_case(name)) return static_cast<uint32_t>(p);
  uint64_t number = 0;
  return name.parse_uint(&number) && number >= 1 && number <= page_count() ? static_cast<uint32_t>(number - 1) : kNone;
}

// What is at the top of the view; from the gap above a page, the page.
PdfView::Spot PdfView::here() const {
  Spot spot;
  spot.page = page_at_row(scroll_y_ + kGap);
  spot.y = static_cast<double>(scroll_y_ - page_top(spot.page)) / units();
  return spot;
}

void PdfView::remember() {
  if (page_count() == 0) return;
  if (back_.count() >= kMaxHistory) back_.remove_at(0);
  (void)back_.push_back(here());
  forward_.clear();
}

void PdfView::show_spot(const Spot& spot) {
  if (page_count() == 0) return;
  const uint32_t page = spot.page < page_count() ? spot.page : page_count() - 1;
  const int64_t down = nearest_row(spot.y * units());
  scroll_y_ = page_top(page) + (down > 0 ? down : -int64_t{kGap});
  update_scroll_bars();
  landed_page_ = page;
  landed_at_ = scroll_y_;
  invalidate();
  fire(changed_);
}

bool PdfView::go_to_page(uint32_t page, bool keep) {
  UiGuard lock(this);
  if (page >= page_count()) return false;
  if (keep) remember();
  show_spot(Spot{page, 0, 0});
  return true;
}

bool PdfView::go_to(const Destination& destination) {
  UiGuard lock(this);
  if (destination.page >= page_count()) return false;
  remember();
  const double tall = info_->sizes[destination.page].height;
  const double y = destination.has_y && destination.y > 0 ? destination.y < tall ? destination.y : tall : 0;
  if (destination.has_x && show_h_) scroll_x_ = nearest(destination.x * units()) + kGap;
  show_spot(Spot{destination.page, 0, y});
  return true;
}

bool PdfView::return_to(List<Spot>* from, List<Spot>* other) {
  UiGuard lock(this);
  if (from->count() == 0) return false;
  const Spot spot = (*from)[from->count() - 1];
  from->remove_at(from->count() - 1);
  (void)other->push_back(here());
  show_spot(spot);
  return true;
}

bool PdfView::go_back() { return return_to(&back_, &forward_); }
bool PdfView::go_forward() { return return_to(&forward_, &back_); }

// --- Links --------------------------------------------------------------------------------------------------------------------------------

bool PdfView::perform(const Action& action) {
  UiGuard lock(this);
  const uint32_t page = current_page(), pages = page_count();
  switch (action.kind) {
    case Action::Kind::None: return false;
    case Action::Kind::Go: return go_to(action.destination);
    case Action::Kind::NextPage: return page + 1 < pages && go_to_page(page + 1);
    case Action::Kind::PreviousPage: return page > 0 && go_to_page(page - 1);
    case Action::Kind::FirstPage: return go_to_page(0);
    case Action::Kind::LastPage: return pages != 0 && go_to_page(pages - 1);
    case Action::Kind::Web:
    case Action::Kind::File: break;
  }
  followed_.kind = action.kind;
  followed_.destination = action.destination;
  if (!followed_.address.assign(action.address)) [[unlikely]] return false;
  fire(link_handler_);
  return true;
}

const Link* PdfView::link(const LinkAt& at, SharedPointer<const PdfPages::Contents>* keep) const {
  if (at.page == kNone) return nullptr;
  *keep = pages_.contents(at.page);
  return *keep && at.index < (*keep)->links.count() ? &(*keep)->links[at.index] : nullptr;
}

PdfView::LinkAt PdfView::link_at(int32_t x, int32_t y) const {
  if (page_count() == 0 || !contains(body_rect(), x, y)) return {};
  const Spot spot = spot_at(x, y);
  const SharedPointer<const PdfPages::Contents> page = pages_.contents(spot.page);
  if (!page) return {};
  for (uint64_t i = page->links.count(); i-- > 0;)      // (the last one lies on top)
    if (page->links[i].box.contains(spot.x, spot.y)) return LinkAt{spot.page, static_cast<uint32_t>(i)};
  return {};
}

void PdfView::point_at(const LinkAt& at) {
  SharedPointer<const PdfPages::Contents> keep;
  const Link* l = link(at, &keep);
  const StringView address = l && (l->action.kind == Action::Kind::Web || l->action.kind == Action::Kind::File) ? l->action.address.view() : StringView();
  if (pointed_.view().equals(address)) return;
  (void)pointed_.assign(address);
  fire(changed_);
}

void PdfView::focus_link(int32_t step) {
  const uint32_t pages = page_count();
  if (pages == 0) return;
  const Rect2D body = body_rect();
  SharedPointer<const PdfPages::Contents> keep;
  const Link* framed = link(framed_, &keep);
  LinkAt next;
  if (framed && intersect(box_rect(framed_.page, framed->box), body).height != 0) {
    if (step > 0 ? framed_.index + 1 < keep->links.count() : framed_.index > 0) next = LinkAt{framed_.page, step > 0 ? framed_.index + 1 : framed_.index - 1};
    else next.page = step > 0 ? framed_.page + 1 : framed_.page - 1;      // (kNone before the first page)
    if (next.page >= pages) return;
    // On to the next page that has links; those whose links are not known yet are beyond what is near the view.
    while (next.page < pages) {
      keep = pages_.contents(next.page);
      if (!keep) return;
      if (keep->links.count()) {
        if (next.page != framed_.page) next.index = step > 0 ? 0 : static_cast<uint32_t>(keep->links.count()) - 1;
        break;
      }
      next.page += step > 0 ? 1 : ~0u;
    }
    if (next.page >= pages) return;
  } else {
    // None is framed here: the first link, or going back the last one, of what is in view.
    const uint32_t first = page_at_row(scroll_y_), last = page_at_row(scroll_y_ + body.height - 1);
    for (uint32_t n = 0; n <= last - first && next.page == kNone; ++n) {
      const uint32_t page = step > 0 ? first + n : last - n;
      keep = pages_.contents(page);
      for (uint64_t i = 0; keep && i < keep->links.count() && next.page == kNone; ++i) {
        const uint64_t index = step > 0 ? i : keep->links.count() - 1 - i;
        if (intersect(box_rect(page, keep->links[index].box), body).height != 0) next = LinkAt{page, static_cast<uint32_t>(index)};
      }
    }
    if (next.page == kNone) return;
  }
  framed_ = next;
  if (const Link* l = link(framed_, &keep)) reveal(framed_.page, l->box, false);
  point_at(framed_);
  invalidate();
}

// --- Text ---------------------------------------------------------------------------------------------------------------------------------

PdfView::TextPlace PdfView::place_at(int32_t x, int32_t y) const {
  const Spot spot = spot_at(x, y);
  const SharedPointer<const PdfPages::Contents> page = pages_.contents(spot.page);
  return TextPlace{spot.page, page ? page->text.place_at(spot.x, spot.y) : 0};
}

void PdfView::select(TextPlace from, TextPlace to) {
  UiGuard lock(this);
  anchor_ = from;
  caret_ = to;
  invalidate();
}

void PdfView::select_all() {
  UiGuard lock(this);
  if (page_count()) select(TextPlace{0, 0}, TextPlace{page_count() - 1, TextPlace::kEnd});
}

void PdfView::clear_selection() {
  UiGuard lock(this);
  anchor_ = caret_;
  invalidate();
}

bool PdfView::copy() {
  UiGuard lock(this);
  if (!can_copy() || !pages_.copy(selection_start(), selection_end())) return false;
  update();      // (without threads it is there already)
  return true;
}

bool PdfView::find(StringView words, bool backwards) {
  UiGuard lock(this);
  if (page_count() == 0) return false;
  const bool from_selection = has_selection();
  const TextPlace start = selection_start();
  uint32_t page = from_selection ? start.page : page_at_row(scroll_y_);
  uint64_t from = backwards ? TextPlace::kEnd : 0;
  if (const SharedPointer<const PdfPages::Contents> contents = pages_.contents(page)) {
    const ArrayView<const PageText::Character> characters = contents->text.characters();
    uint64_t at = start.index;
    if (!from_selection) {
      const double top = static_cast<double>(scroll_y_ - page_top(page)) / units();
      at = 0;
      while (at < characters.size() && characters[at].box.y1 < top) ++at;
    }
    if (at < characters.size()) from = uint64_t{characters[at].offset} + (from_selection && !backwards);
    else from = TextPlace::kEnd;
  }
  const bool good = pages_.find(words, page, from, backwards);
  update();
  return good;
}

PdfView::TextPlace PdfView::moved(int32_t step, bool word) const {
  const SharedPointer<const PdfPages::Contents> page = pages_.contents(caret_.page);
  if (!page) return caret_;
  const uint64_t n = page->text.characters().size(), at = caret_.index < n ? caret_.index : n;
  if (step > 0 ? at >= n : at == 0) {      // on to the neighbouring page
    if (step > 0) return caret_.page + 1 < page_count() ? TextPlace{caret_.page + 1, 0} : TextPlace{caret_.page, n};
    const SharedPointer<const PdfPages::Contents> before = caret_.page > 0 ? pages_.contents(caret_.page - 1) : SharedPointer<const PdfPages::Contents>();
    return before ? TextPlace{caret_.page - 1, before->text.characters().size()} : TextPlace{caret_.page, 0};
  }
  if (!word) return TextPlace{caret_.page, step > 0 ? at + 1 : at - 1};
  uint64_t first = 0, last = 0;
  page->text.word_at(step > 0 ? at : at - 1, &first, &last);
  return TextPlace{caret_.page, step > 0 ? last : first};
}

// The place above or below the caret, a line from it.
PdfView::TextPlace PdfView::moved_line(int32_t step) const {
  const SharedPointer<const PdfPages::Contents> page = pages_.contents(caret_.page);
  if (!page) return caret_;
  const ArrayView<const PageText::Character> characters = page->text.characters();
  const uint64_t n = characters.size(), at = caret_.index < n ? caret_.index : n;
  if (n == 0) return moved(step, false);
  const uint64_t here = at < n ? at : n - 1;
  const double x = at < n ? characters[here].box.x0 : characters[here].box.x1;
  uint64_t first = 0, last = 0;
  page->text.line_at(here, &first, &last);
  if (step > 0 ? last >= n : first == 0) return step > 0 && at < n ? TextPlace{caret_.page, n} : step < 0 && at > 0 ? TextPlace{caret_.page, 0} : moved(step, false);
  page->text.line_at(step > 0 ? last : first - 1, &first, &last);
  uint64_t best = first;
  double least = 1e300;
  for (uint64_t i = first; i <= last; ++i) {
    const double edge = i < last ? characters[i].box.x0 : characters[last - 1].box.x1, away = edge > x ? edge - x : x - edge;
    if (away < least) least = away, best = i;
  }
  return TextPlace{caret_.page, best};
}

void PdfView::extend(TextPlace to) {
  caret_ = to;
  if (const SharedPointer<const PdfPages::Contents> page = pages_.contents(to.page)) {
    const ArrayView<const PageText::Character> characters = page->text.characters();
    if (!characters.empty()) reveal(to.page, characters[to.index < characters.size() ? to.index : characters.size() - 1].box, false);
  }
  invalidate();
}

// --- Layout and painting ------------------------------------------------------------------------------------------------------------------

void PdfView::layout() {
  update();
  const int32_t width = static_cast<int32_t>(bounds_.width), height = static_cast<int32_t>(bounds_.height);
  if (width != laid_width_ || height != laid_height_) {
    laid_width_ = width;
    laid_height_ = height;
    fit_zoom();
  }
  update_scroll_bars();
  const Rect2D body = body_rect();
  place(vscroll_, {width - kBorder - ScrollBar::kThickness, kBorder, static_cast<uint32_t>(ScrollBar::kThickness), body.height});
  place(hscroll_, {kBorder, height - kBorder - ScrollBar::kThickness, body.width, static_cast<uint32_t>(ScrollBar::kThickness)});
  ask();
  const uint32_t page = current_page();
  if (page_count() && page != told_page_) {
    told_page_ = page;
    fire(changed_);
  }
  Control::layout();
}

void PdfView::ask() {
  const uint32_t pages = page_count();
  const Rect2D body = body_rect();
  if (pages == 0 || body.width == 0 || body.height == 0) return;
  const uint32_t percent = scale_percent();
  const double scale = units() * percent / 100, per_unit = percent / 100.0;
  const int32_t bw = static_cast<int32_t>(body.width), bh = static_cast<int32_t>(body.height);
  PdfPages::Wanted wanted[PdfPages::kMaxWanted];
  uint32_t count = 0;
  const auto add = [&](uint32_t page, bool in_view) {
    if (count >= PdfPages::kMaxWanted) return;
    const int32_t w = nearest(info_->sizes[page].width * scale), h = nearest(info_->sizes[page].height * scale);
    const IRect whole{0, 0, w > 1 ? w : 1, h > 1 ? h : 1};
    PdfPages::Wanted& one = wanted[count];
    one.page = page;
    one.scale = scale;
    one.in_view = in_view;
    one.needed = one.area = whole;
    if (int64_t{whole.x1} * whole.y1 > kWholePixels) {
      if (!in_view) return;
      // A part of it: what shows, and when it has to be drawn some more around that.
      const Rect2D sheet = page_rect(page);
      const double left = body.x - sheet.x, top = static_cast<double>(body.y) - sheet.y;
      const auto part = [&](double more) {
        const double mx = bw * more, my = bh * more;
        return IRect{floor_of((left - mx) * per_unit), floor_of((top - my) * per_unit), ceiling_of((left + bw + mx) * per_unit), ceiling_of((top + bh + my) * per_unit)}.intersect(whole);
      };
      one.needed = part(0);
      one.area = part(0.5);
    }
    if (!one.needed.empty()) ++count;
  };
  const uint32_t first = page_at_row(scroll_y_), last = page_at_row(scroll_y_ + bh - 1);
  for (uint32_t p = first; p <= last; ++p) add(p, true);
  if (last + 1 < pages) add(last + 1, false);
  if (first > 0) add(first - 1, false);
  pages_.want(ArrayView<const PdfPages::Wanted>(wanted, count));
}

// `sheet`: the page, in the coordinates of the body's frame.
void PdfView::draw_image(Painter& painter, const Rect2D& sheet, PdfPages::Image& image) const {
  const graphics::Surface surface = image.surface();
  if (!surface.valid()) return;
  graphics::IRenderer2D& r = painter.renderer();
  const Rect2D clip = painter.clip_rect();
  for (uint32_t i = 0; i < r.device_views(); ++i) {
    graphics::DeviceView v;
    if (!r.device_view(i, &v)) continue;
    if (image.scale == units() * v.percent / 100) {      // pixel for pixel
      const auto device_x = [&](int32_t x) { return graphics::units_to_device(x - v.origin_x, v.percent); };
      const auto device_y = [&](int32_t y) { return graphics::units_to_device(y - v.origin_y, v.percent); };
      const int32_t cx = device_x(clip.x), cy = device_y(clip.y);
      const Rect2D here{cx, cy, static_cast<uint32_t>(device_x(clip.x + static_cast<int32_t>(clip.width)) - cx), static_cast<uint32_t>(device_y(clip.y + static_cast<int32_t>(clip.height)) - cy)};
      const Rect2D whole{device_x(painter.origin_x() + sheet.x) + image.area.x0, device_y(painter.origin_y() + sheet.y) + image.area.y0, surface.width, surface.height};
      const Rect2D part = intersect(here, whole);
      if (part.width && part.height) v.device->draw_image(surface, {part.x - whole.x, part.y - whole.y, part.width, part.height}, part.x, part.y);
      continue;
    }
    // Another zoom or another monitor: stretched until there is a better one.
    const double k = units() / image.scale;      // units a pixel of the picture
    const double left = painter.origin_x() + sheet.x + image.area.x0 * k, top = painter.origin_y() + sheet.y + image.area.y0 * k;
    const Rect2D whole{nearest(left), nearest(top), static_cast<uint32_t>(nearest(surface.width * k)), static_cast<uint32_t>(nearest(surface.height * k))};
    const Rect2D part = intersect(clip, whole);
    if (part.width == 0 || part.height == 0) continue;
    const float pw = static_cast<float>(surface.width), ph = static_cast<float>(surface.height);
    float x0 = static_cast<float>((part.x - left) / k), y0 = static_cast<float>((part.y - top) / k);
    float x1 = x0 + static_cast<float>(part.width / k), y1 = y0 + static_cast<float>(part.height / k);
    x0 = x0 < 0 ? 0 : x0;
    y0 = y0 < 0 ? 0 : y0;
    x1 = x1 > pw ? pw : x1;
    y1 = y1 > ph ? ph : y1;
    if (x1 - x0 < 0.01f || y1 - y0 < 0.01f) continue;
    v.units->draw_image_scaled(surface, {x0, y0, x1 - x0, y1 - y0}, part, graphics::ImageFilter::Bilinear);
  }
}

void PdfView::draw_selection(Painter& painter, uint32_t page, uint32_t color) const {
  const TextPlace start = selection_start(), end = selection_end();
  if (!has_selection() || page < start.page || page > end.page) return;
  const SharedPointer<const PdfPages::Contents> contents = pages_.contents(page);
  if (!contents) return;
  const ArrayView<const PageText::Character> characters = contents->text.characters();
  const uint64_t last = page == end.page && end.index < characters.size() ? end.index : characters.size();
  Box line;
  bool any = false;
  uint32_t number = 0;
  const auto flush = [&] {
    if (!any) return;
    Rect2D r = box_rect(page, line);
    r.x -= kBorder;
    r.y -= kBorder;
    painter.fill(r, color);
  };
  for (uint64_t i = page == start.page ? start.index : 0; i < last; ++i) {
    const PageText::Character& c = characters[i];
    if (!any || c.line != number) {
      flush();
      line = c.box;
      number = c.line;
      any = true;
      continue;
    }
    line.x0 = c.box.x0 < line.x0 ? c.box.x0 : line.x0;
    line.y0 = c.box.y0 < line.y0 ? c.box.y0 : line.y0;
    line.x1 = c.box.x1 > line.x1 ? c.box.x1 : line.x1;
    line.y1 = c.box.y1 > line.y1 ? c.box.y1 : line.y1;
  }
  flush();
}

void PdfView::paint(Painter& painter) {
  const Theme& t = painter.theme();
  const Rect2D all{0, 0, bounds_.width, bounds_.height};
  painter.fill(all, page_count() ? t.shadow : t.field);
  painter.bevel(all, true);
  if (show_h_)
    painter.fill({static_cast<int32_t>(bounds_.width) - kBorder - ScrollBar::kThickness, static_cast<int32_t>(bounds_.height) - kBorder - ScrollBar::kThickness, static_cast<uint32_t>(ScrollBar::kThickness),
                  static_cast<uint32_t>(ScrollBar::kThickness)}, t.face);
  painter.push_frame(body_rect());
  if (painter.clip_empty()) {
    painter.pop_frame();
    return;
  }
  const Rect2D body{0, 0, body_rect().width, body_rect().height};
  if (page_count() == 0) {
    int32_t lines = 1;
    for (const char c : hint_.view()) lines += c == '\n';
    int32_t y = (static_cast<int32_t>(body.height) - lines * Painter::kGlyphHeight) / 2;
    for (StringView rest = hint_; !rest.empty(); y += Painter::kGlyphHeight) {
      const uint64_t end = rest.find('\n');
      painter.text_centered({0, y, body.width, static_cast<uint32_t>(Painter::kGlyphHeight)}, end == StringView::npos ? rest : rest.first(end), t.text);
      rest = end == StringView::npos ? StringView() : rest.without_prefix(end + 1);
    }
    if (focused()) painter.focus_frame({2, 2, body.width > 4 ? body.width - 4 : 0, body.height > 4 ? body.height - 4 : 0});
    painter.pop_frame();
    return;
  }
  const uint32_t last = page_at_row(scroll_y_ + body.height - 1);
  const double scale = units() * scale_percent() / 100;
  const uint32_t mark = (focused() ? t.selection : t.dark) & 0xFFFFFF;
  for (uint32_t page = page_at_row(scroll_y_); page <= last; ++page) {
    Rect2D sheet = page_rect(page);
    sheet.x -= kBorder;
    sheet.y -= kBorder;
    painter.outline({sheet.x - 1, sheet.y - 1, sheet.width + 2, sheet.height + 2}, t.dark);
    painter.fill(sheet, kPaper);
    List<SharedPointer<PdfPages::Image>> images(allocator());
    pages_.images(page, [&](const SharedPointer<PdfPages::Image>& i) { (void)images.push_back(i); });
    painter.push_frame(sheet);      // (a picture made for another zoom may be a pixel larger)
    const Rect2D own{0, 0, sheet.width, sheet.height};
    bool failed = false;
    for (const bool exact : kStretchedFirst)
      for (const SharedPointer<PdfPages::Image>& image : images) {
        if ((image->scale == scale) == exact) draw_image(painter, own, *image);
        failed |= image->scale == scale && image->bytes == 0;
      }
    if (failed) painter.text_centered(own, "There is not enough memory to show this page.", t.text);
    painter.pop_frame();
    draw_selection(painter, page, 0x60000000u | mark);
  }
  SharedPointer<const PdfPages::Contents> keep;
  if (const Link* framed = focused() ? link(framed_, &keep) : nullptr) {
    const Rect2D box = box_rect(framed_.page, framed->box);
    painter.focus_frame({box.x - kBorder - 1, box.y - kBorder - 1, box.width + 2, box.height + 2});
  } else if (focused()) {
    painter.focus_frame({1, 1, body.width > 2 ? body.width - 2 : 0, body.height > 2 ? body.height - 2 : 0});
  }
  painter.pop_frame();
}

// --- Input --------------------------------------------------------------------------------------------------------------------------------

void PdfView::on_mouse_down(const MouseArgs& args) {
  if (args.button != MouseButton::Left || page_count() == 0 || !contains(body_rect(), args.x, args.y)) return;
  const uint64_t now = clock_ ? *clock_ : 0;
  const auto near = [](int32_t a, int32_t b) { return a - b <= 3 && b - a <= 3; };
  const bool again = clock_ && clicks_ && now - last_click_us_ <= kDoubleClickUs && near(args.x, click_x_) && near(args.y, click_y_);
  clicks_ = again ? clicks_ % 3 + 1 : 1;
  last_click_us_ = now;
  click_x_ = args.x;
  click_y_ = args.y;
  framed_ = pressed_ = link_at(args.x, args.y);
  const TextPlace at = place_at(args.x, args.y);
  if (clicks_ > 1 && pressed_.page == kNone) {
    if (const SharedPointer<const PdfPages::Contents> page = pages_.contents(at.page)) {
      const Spot spot = spot_at(args.x, args.y);
      // (the character under the pointer, not the place between two)
      uint64_t index = at.index;
      if (index > 0 && index <= page->text.characters().size() && page->text.characters()[index - 1].box.contains(spot.x, spot.y)) --index;
      uint64_t first = 0, last = 0;
      if (clicks_ == 2) page->text.word_at(index, &first, &last);
      else page->text.line_at(index, &first, &last);
      select(TextPlace{at.page, first}, TextPlace{at.page, last});
    }
    return;
  }
  anchor_ = caret_ = at;
  dragging_ = true;
  invalidate();
}

void PdfView::on_mouse_move(const MouseArgs& args) {
  if (!dragging_) {
    point_at(link_at(args.x, args.y));
    return;
  }
  // (dragged past an edge, the pages follow)
  const Rect2D body = body_rect();
  if (args.y < body.y) scroll_to(scroll_y_ - kLineStep);
  else if (args.y >= body.y + static_cast<int32_t>(body.height)) scroll_to(scroll_y_ + kLineStep);
  const TextPlace at = place_at(args.x, args.y);
  if (at == caret_) return;
  caret_ = at;
  invalidate();
}

void PdfView::on_mouse_up(const MouseArgs& args) {
  if (!dragging_) return;
  dragging_ = false;
  const LinkAt pressed = pressed_;
  pressed_ = LinkAt();
  if (has_selection() || pressed.page == kNone || !(link_at(args.x, args.y) == pressed)) return;
  SharedPointer<const PdfPages::Contents> keep;
  if (const Link* l = link(pressed, &keep)) (void)perform(l->action);
}

void PdfView::on_mouse_leave() { point_at(LinkAt()); }

void PdfView::on_mouse_wheel(const MouseArgs& args) { scroll_to(scroll_y_ + (args.wheel > 0 ? -2 * kLineStep : args.wheel < 0 ? 2 * kLineStep : 0)); }

CursorShape PdfView::cursor_shape(int32_t x, int32_t y) const {
  if (page_count() == 0 || !contains(body_rect(), x, y)) return CursorShape::Arrow;
  if (dragging_ && has_selection()) return CursorShape::IBeam;
  if (link_at(x, y).page != kNone) return CursorShape::Hand;
  const Spot spot = spot_at(x, y);
  if (const SharedPointer<const PdfPages::Contents> page = pages_.contents(spot.page))
    for (const PageText::Character& c : page->text.characters())
      if (c.box.contains(spot.x, spot.y)) return CursorShape::IBeam;
  return CursorShape::Arrow;
}

bool PdfView::on_key(const KeyArgs& args) {
  using namespace hardware;
  constexpr uint8_t kHome = 0x4A, kEnd = 0x4D, kInsert = 0x49;
  const bool shift = (args.modifiers & modifier::kShift) != 0, ctrl = (args.modifiers & modifier::kControl) != 0;
  if ((args.modifiers & (modifier::kLeftAlt | modifier::kRightAlt)) || page_count() == 0) return false;
  const uint32_t page = current_page();
  if (ctrl) {
    switch (args.usage) {
      case key::kA: select_all(); return true;
      case key::kA + 2:
        if (shift) break;      // (the application's)
        (void)copy();
        return true;
      case kInsert: (void)copy(); return true;
      case key::kPageUp:
        if (page > 0) (void)go_to_page(page - 1, false);
        return true;
      case key::kPageDown:
        if (page + 1 < page_count()) (void)go_to_page(page + 1, false);
        return true;
      default: break;
    }
  }
  const int32_t tall = static_cast<int32_t>(body_rect().height), screen = tall > 2 * kLineStep ? tall - kLineStep : kLineStep;
  if (shift) {
    const SharedPointer<const PdfPages::Contents> here = pages_.contents(caret_.page);
    uint64_t first = 0, last = 0;
    if (here) here->text.line_at(caret_.index, &first, &last);
    switch (args.usage) {
      case key::kLeft: extend(moved(-1, ctrl)); return true;
      case key::kRight: extend(moved(1, ctrl)); return true;
      case key::kUp: extend(moved_line(-1)); return true;
      case key::kDown: extend(moved_line(1)); return true;
      case kHome: extend(ctrl ? TextPlace{0, 0} : TextPlace{caret_.page, first}); return true;
      case kEnd: extend(ctrl ? TextPlace{page_count() - 1, TextPlace::kEnd} : TextPlace{caret_.page, last}); return true;
      case key::kSpace: scroll_to(scroll_y_ - screen); return true;
      default: return false;
    }
  }
  if (ctrl && args.usage != kHome && args.usage != kEnd && args.usage != key::kLeft && args.usage != key::kRight) return false;
  switch (args.usage) {
    case key::kUp: scroll_to(scroll_y_ - kLineStep); return true;
    case key::kDown: scroll_to(scroll_y_ + kLineStep); return true;
    case key::kLeft:
    case key::kRight: {
      const int32_t step = args.usage == key::kRight ? 1 : -1;
      if (!ctrl) {
        focus_link(step);
        return true;
      }
      scroll_x_ += step * kLineStep;
      update_scroll_bars();
      invalidate();
      return true;
    }
    case key::kPageUp: scroll_to(scroll_y_ - screen); return true;
    case key::kPageDown:
    case key::kSpace: scroll_to(scroll_y_ + screen); return true;
    case kHome: scroll_to(0); return true;
    case kEnd: scroll_to(total_height()); return true;
    case key::kEnter:
    case key::kKeypadEnter: {
      SharedPointer<const PdfPages::Contents> keep;
      const Link* l = link(framed_, &keep);
      return l && perform(l->action);
    }
    case key::kEscape:
      if (!has_selection() && framed_.page == kNone) return false;
      framed_ = LinkAt();
      point_at(framed_);
      clear_selection();
      return true;
    default: return false;
  }
}

void PdfView::opening(void* self, Control&) {
  auto* view = static_cast<PdfView*>(self);
  if (view->copy_item_) view->copy_item_->set_enabled(view->can_copy());
  if (view->select_item_) view->select_item_->set_enabled(view->page_count() != 0);
}

// --- What it says -------------------------------------------------------------------------------------------------------------------------

void PdfView::describe(ControlDescription* out) const {
  out->is("document", info_ ? info_->title.view() : StringView());
  out->read_only = true;
  if (page_count() == 0) {
    out->holds(hint_);
    return;
  }
  const Rect2D body = body_rect();
  const uint32_t first = page_at_row(scroll_y_), last = page_at_row(scroll_y_ + body.height);
  String text(allocator());
  for (uint32_t page = first; page <= last; ++page)
    if (const SharedPointer<const PdfPages::Contents> contents = pages_.contents(page)) (void)((text.empty() || text.push_back('\n')) && text.append(contents->text.text()));
  out->holds(text);
  for (uint32_t page = first; page <= last && out->wants_more(); ++page) {
    const SharedPointer<const PdfPages::Contents> contents = pages_.contents(page);
    if (!contents) continue;
    for (uint32_t i = 0; i < contents->links.count() && i < (1u << 16) && out->wants_more(); ++i) {
      const Link& l = contents->links[i];
      // Called by the words it is on, else by where it leads.
      const ArrayView<const PageText::Character> characters = contents->text.characters();
      uint64_t from = characters.size(), to = 0;
      for (uint64_t c = 0; c < characters.size(); ++c) {
        const Box& b = characters[c].box;
        if (!l.box.contains((b.x0 + b.x1) / 2, (b.y0 + b.y1) / 2)) continue;
        from = c < from ? c : from;
        to = c + 1;
      }
      const StringView words = from < to ? contents->text.between(from, to).trimmed() : StringView();
      const StringView name = !words.empty() ? words : !l.action.address.empty() ? l.action.address.view() : StringView("link");
      if (ControlDescription::Part* part = out->add(name, intersect(box_rect(page, l.box), body), ((page - first) << 16) | i)) part->selected = framed_ == LinkAt{page, i};
    }
  }
}

void PdfView::reveal_part(uint32_t key) {
  if (page_count() == 0) return;
  const LinkAt at{page_at_row(scroll_y_) + (key >> 16), key & 0xFFFF};
  SharedPointer<const PdfPages::Contents> keep;
  if (const Link* l = link(at, &keep)) reveal(at.page, l->box, false);
}

}  // namespace gui
