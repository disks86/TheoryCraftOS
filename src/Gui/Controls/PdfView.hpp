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

// Shows a PDF document (document::pdf::PdfPages): its pages under each other, at any zoom, with the text in them to select and copy and the links to follow.
// The pages are drawn by a thread of the document's; until one is there, its sheet is white, or shows the picture of another zoom stretched.
//
// Mouse: the wheel scrolls; a click on a link follows it; a drag selects text, a double click a word, a third click the line.
// Keyboard: Up and Down scroll by a line, Page Up, Page Down and Space by a screenful, Ctrl+Page Up and Ctrl+Page Down go to the page before and after, Home and
// End to the ends of the document, Ctrl+Left and Ctrl+Right scroll sideways. Left and Right go from link to link, beginning with those in view, and Enter
// follows the one that is framed. Shift with the arrows, Home or End selects, with Ctrl by words; Ctrl+A selects everything, Ctrl+C or Ctrl+Insert copies,
// Escape takes the selection and the frame away.
//
// Where the reader has been is remembered when a link, the outline or a page number leads away: go_back() and go_forward().
#pragma once
#include "Document/Pdf/PdfPages.hpp"
#include "Gui/Control.hpp"
#include "Gui/Controls/ContextMenu.hpp"
#include "Gui/Controls/ScrollBar.hpp"

namespace gui {

class PdfView : public Control {
 public:
  using PdfPages = document::pdf::PdfPages;
  using TextPlace = document::pdf::TextPlace;
  using Box = document::pdf::Box;

  static constexpr int32_t kBorder = 2, kGap = 8;
  static constexpr double kLeastZoom = 10, kMostZoom = 800;
  static constexpr uint32_t kNone = ~0u;
  static constexpr uint64_t kDoubleClickUs = 500000;

  explicit PdfView(allocators::IAllocator& allocator);
  ~PdfView() { pages_.shut_down(); }

  PdfPages& pages() { return pages_; }
  // Something is other than it was: the document, the page, the zoom, what was searched for, what there is to copy. Call update() then. (It can come again while
  // nothing changed.)
  void on_changed(Handler handler) { UiGuard lock(this); changed_ = handler; }
  // Takes up what the document's thread has done. The view does so by itself when it is painted.
  void update();
  // What is shown while there is no document, a line or several.
  void set_hint(StringView text) { UiGuard lock(this); if (!hint_.view().equals(text)) { (void)hint_.assign(text); invalidate(); } }
  StringView hint() const { return hint_; }

  // --- Where
  uint32_t page_count() const { return info_ ? static_cast<uint32_t>(info_->sizes.count()) : 0; }
  const PdfPages::Info* info() const { return info_.get(); }
  uint32_t current_page() const;
  // What the page is called: its label, or its number.
  bool page_name(uint32_t page, String* out) const;
  // The page that is called so, or has that number; kNone: there is none.
  uint32_t page_named(StringView name) const;
  // To the top of a page, or to a place on it. `remember`: go_back() returns here.
  bool go_to_page(uint32_t page, bool remember = true);
  bool go_to(const document::pdf::Destination& destination);
  bool go_back();
  bool go_forward();
  bool can_go_back() const { return back_.count() != 0; }
  bool can_go_forward() const { return forward_.count() != 0; }

  // --- How large
  enum class Fit : uint8_t { None, Width, Page };
  Fit fit() const { return fit_; }
  void set_fit(Fit fit);
  double zoom() const { return zoom_; }      // percent
  void set_zoom(double percent);
  void zoom_step(int32_t steps);             // through the usual zooms, up or down

  // --- Links. Those inside the document are followed here; for the others the handler is called, and followed() says what the link asks for.
  void on_link(Handler handler) { UiGuard lock(this); link_handler_ = handler; }
  const document::pdf::Action& followed() const { return followed_; }
  bool perform(const document::pdf::Action& action);      // a link's, or one of the outline
  // The address or file the link under the pointer, or the framed one, leads to ("": none, or inside the document).
  StringView pointed_address() const { return pointed_; }

  // --- Text
  bool has_selection() const { return !(anchor_ == caret_); }
  bool may_copy() const { return info_ && info_->may_copy; }
  bool can_copy() const { return has_selection() && may_copy(); }
  bool copy();
  void select_all();
  void clear_selection();
  void select(TextPlace from, TextPlace to);
  TextPlace selection_start() const { return anchor_ < caret_ ? anchor_ : caret_; }
  TextPlace selection_end() const { return anchor_ < caret_ ? caret_ : anchor_; }
  // True once after a copy that had to leave some of the text out.
  bool take_copy_cut() { UiGuard lock(this); const bool cut = copy_cut_; copy_cut_ = false; return cut; }
  // Looks for the next place (or the one before) from the selection, or from the top of the view. What is found gets selected.
  bool find(StringView words, bool backwards);
  PdfPages::Found found() { return pages_.found(); }

  void set_clock(const uint64_t* now_us) { UiGuard lock(this); clock_ = now_us; }
  ContextMenu& menu() { return context_; }
  ScrollBar& vertical_scroll_bar() { return vscroll_; }
  ScrollBar& horizontal_scroll_bar() { return hscroll_; }
  Rect2D body_rect() const;
  // Where a page, or something on it, is in this control (not cut to what is in view).
  Rect2D page_rect(uint32_t page) const;
  Rect2D box_rect(uint32_t page, const Box& box) const;
  int64_t scroll_position() const { return scroll_y_; }
  void scroll_to(int64_t y);

  bool focusable() const override { return true; }
  void layout() override;
  void paint(Painter& painter) override;
  void on_mouse_down(const MouseArgs& args) override;
  void on_mouse_move(const MouseArgs& args) override;
  void on_mouse_up(const MouseArgs& args) override;
  void on_mouse_leave() override;
  void on_mouse_wheel(const MouseArgs& args) override;
  void on_mouse_wheel_x(const MouseArgs& args) override { if (hscroll_.visible()) hscroll_.on_mouse_wheel_x(args); }
  bool scrolls_sideways() const override { return hscroll_.visible(); }
  bool on_key(const KeyArgs& args) override;
  void on_focus_changed(bool) override { invalidate(); }
  CursorShape cursor_shape(int32_t x, int32_t y) const override;
  void describe(ControlDescription* out) const override;
  void reveal_part(uint32_t key) override;

 protected:
  Size default_size() const override { return {320, 240}; }

 private:
  struct Spot {
    uint32_t page = 0;
    double x = 0, y = 0;                     // points
  };
  struct LinkAt {
    uint32_t page = kNone, index = 0;
    bool operator==(const LinkAt&) const = default;
  };
  static constexpr uint32_t kMaxHistory = 100;

  double units() const { return zoom_ * 96 / (72 * 100); }      // to the point
  uint32_t scale_percent() const;
  int64_t page_top(uint32_t page) const;                        // in the rows of the whole document
  int32_t page_width(uint32_t page) const;                      // units
  int32_t page_height(uint32_t page) const;
  int32_t page_left(uint32_t page) const;                       // in the body, as it is scrolled
  int64_t total_height() const;
  int32_t total_width() const;
  uint32_t page_at_row(int64_t row) const;                      // the one the row is on, or above
  Spot spot_at(int32_t x, int32_t y) const;                     // of this control
  bool load();                                                  // (the document is another one)
  void fit_zoom();
  void apply_zoom(double percent, int32_t at_row);              // what is at that row of the body stays there
  void update_scroll_bars();
  void ask();                                                   // for the pages that are needed
  Spot here() const;
  void remember();
  bool return_to(List<Spot>* from, List<Spot>* other);
  void show_spot(const Spot& spot);
  void reveal(uint32_t page, const Box& box, bool in_middle);
  void draw_image(Painter& painter, const Rect2D& sheet, PdfPages::Image& image) const;
  void draw_selection(Painter& painter, uint32_t page, uint32_t color) const;
  const document::pdf::Link* link(const LinkAt& at, SharedPointer<const PdfPages::Contents>* keep) const;
  LinkAt link_at(int32_t x, int32_t y) const;
  void focus_link(int32_t step);
  void point_at(const LinkAt& at);                              // sets pointed_
  TextPlace place_at(int32_t x, int32_t y) const;
  void extend(TextPlace to);
  TextPlace moved(int32_t step, bool word) const;               // the caret's neighbours
  TextPlace moved_line(int32_t step) const;
  static void scrolled(void* self, Control&);
  static void scrolled_sideways(void* self, Control&);
  static void opening(void* self, Control&);
  static void run_copy(void* self, Control&) { (void)static_cast<PdfView*>(self)->copy(); }
  static void run_select_all(void* self, Control&) { static_cast<PdfView*>(self)->select_all(); }
  static void pages_changed(void* self, uint32_t what);

  mutable PdfPages pages_;
  SharedPointer<const PdfPages::Info> info_;
  List<double> tops_;                        // of the pages, in points, without the gaps; one more than there are pages
  double widest_ = 0, tallest_ = 0;
  uint32_t serial_ = 0, found_serial_ = 0, landed_page_ = 0;
  int64_t landed_at_ = -1;                   // the view was brought to landed_page_, and is there as long as it is scrolled to this
  double zoom_ = 100;
  Fit fit_ = Fit::Width;
  int64_t scroll_y_ = 0;
  int32_t scroll_x_ = 0, laid_width_ = 0, laid_height_ = 0;
  uint32_t bar_shift_ = 0, told_page_ = kNone;
  bool show_h_ = false, syncing_ = false, dragging_ = false, copy_cut_ = false;
  TextPlace anchor_, caret_;
  LinkAt framed_, pressed_;
  List<Spot> back_, forward_;
  document::pdf::Action followed_;
  String pointed_, hint_, clipboard_fallback_;
  ScrollBar vscroll_, hscroll_;
  ContextMenu context_;
  MenuItem *copy_item_ = nullptr, *select_item_ = nullptr;
  Handler changed_, link_handler_;
  const uint64_t* clock_ = nullptr;
  uint64_t last_click_us_ = 0;
  uint32_t clicks_ = 0;
  int32_t click_x_ = 0, click_y_ = 0;
};

}  // namespace gui
