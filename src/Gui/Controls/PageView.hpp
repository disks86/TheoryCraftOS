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

// Shows a browser::HtmlDocument: the page laid out in the width of the control, on a white background, with headings and bold text drawn heavy,
// links blue and underlined (red while the pointer is over one), code on a shaded background and rules as lines. The mouse wheel, the scroll bar,
// the arrow keys, Page Up / Page Down, Home / End and Space scroll; a click on a link fires the link handler (clicked_link() is where it leads, as
// written in the page). The view owns the document it shows; set_document() hands it a new one (and returns to the top).
#pragma once
#include "Browser/HtmlDocument.hpp"
#include "Browser/ObjectTypes.hpp"
#include "Browser/PageLayout.hpp"
#include "Browser/PagePicture.hpp"
#include "Font/FontSet.hpp"
#include "Paint/HitTest.hpp"
#include "Gui/Control.hpp"
#include "Gui/Controls/PageText.hpp"
#include "Gui/Controls/PageRasterizer.hpp"
#include "Gui/Controls/ScrollBar.hpp"
#include "Utility/UniquePointer.hpp"

namespace gui {

class PageView : public Control {
 public:
  static constexpr int32_t kMargin = 8, kLineHeight = 16;

  explicit PageView(allocators::IAllocator& allocator);
  ~PageView();

  // Shows `document` (nullptr: a blank page). The view goes back to the top unless `keep_scroll` (the same page drawn again).
  void set_document(UniquePointer<browser::HtmlDocument> document, bool keep_scroll = false);
  const browser::HtmlDocument* document() const { return document_.get(); }

  // --- The page as pixels (what the browser uses). Shows a picture made by browser::Page::render_picture(): it is drawn at its size, scrolls by
  // pixels, and what is under the pointer is found in it. Showing a picture replaces the document, and the other way round. The picture is laid out for
  // viewport_width() (the control's width less the scroll bar), which fires the resize handler whenever it or viewport_height() changes.
  void set_picture(UniquePointer<browser::PagePicture> picture, bool keep_scroll = false);
  const browser::PagePicture* picture() const { return picture_.get(); }
  bool shows_picture() const { return picture_mode_; }
  // Everything the view says and is told about the page (its size, where it is scrolled to, where a click was) is in CSS pixels, whatever the zoom.
  int32_t viewport_width() const { return to_css(viewport_w_, zoom_); }
  int32_t viewport_height() const { return to_css(viewport_h_, zoom_); }
  int32_t scroll_x() const { return to_css(scroll_.x, picture_zoom()); }
  int32_t scroll_y() const { return to_css(scroll_.y, picture_zoom()); }
  void scroll_to(int32_t x, int32_t y) { scroll_to_pixel({from_css(x), from_css(y)}); }

  // --- Zoom: how large a CSS pixel is, in percent. A new one changes the viewport, which fires the resize handler: whoever lays the page out then does so
  // again and gives the view a picture of that zoom (PagePicture::set_zoom). The picture on show stays until then.
  static constexpr uint32_t kMinZoom = 50, kMaxZoom = 300;
  uint32_t zoom() const { return zoom_; }
  void set_zoom(uint32_t percent);
  // The next larger or smaller of the usual sizes (the same one at the end of them).
  static uint32_t next_zoom(uint32_t percent, bool larger);

  // --- Selecting text (a picture only): with the mouse (a drag, a double click takes the word), and with Shift and the arrow keys, Home and End.
  // Ctrl+C or Ctrl+Insert copies it, Ctrl+A selects the whole page.
  bool has_selection() const { return picture_mode_ && anchor_ != caret_; }
  [[nodiscard]] bool selected_text(String* out) const;
  bool copy_selection();      // false: nothing is selected, or it could not be copied
  void select_all();
  void clear_selection();
  // Fires when the text that is selected changes (also when it goes with the page).
  void on_selection_changed(Handler handler) { UiGuard lock(this); selection_handler_ = handler; }
  // What time it is in milliseconds, for double clicks (it must outlive the view; nullptr: there are none).
  void set_clock(const uint64_t* now_ms) { UiGuard lock(this); clock_ = now_ms; }

  // --- Finding words on the page (a picture only), whatever their case and accents. All places are marked; the current one is selected and scrolled to.
  // Looks for `words` ("": no more) and goes to the first place from the selection or the top of the view on. The words are looked for again in every new
  // picture of the page. False: they are not there.
  bool find(StringView words);
  bool find_next(bool forward);      // round the end of the page
  void stop_finding();               // no place is marked any more; what is selected stays
  bool at_found() const { return found_at_ < found_.count() && selection() == found_[found_at_]; }      // the current one is selected
  uint64_t find_count() const { return found_.count(); }
  uint64_t find_index() const { return found_at_; }      // which of them is the current one
  // The serial of the link element the pointer is on or that was clicked (0: none).
  uint32_t hovered_link_node() const { return hovered_link_node_; }

  // --- Links
  void on_link_clicked(Handler handler) { UiGuard lock(this); link_handler_ = handler; }
  StringView clicked_link() const { return clicked_link_.view(); }
  // Fires when the pointer moves on to or off a link; hovered_link() is where it leads ("" off a link).
  void on_hover_changed(Handler handler) { UiGuard lock(this); hover_handler_ = handler; }
  StringView hovered_link() const { return hovered_link_.view(); }
  // What it is relative to, for a link in a frame of the page (else "": the address of the page).
  StringView hovered_link_base() const { return hovered_base_.view(); }
  // Where the link at a point of this control leads (false if there is none there).
  bool link_at(int32_t x, int32_t y, String* target) const;

  // Fires when the pointer moves on to another node of the page (or is pressed or released on it); pointer_node() is its serial (0 off every node).
  void on_pointer_changed(Handler handler) { UiGuard lock(this); pointer_handler_ = handler; }
  uint32_t pointer_node() const { return pointer_node_; }
  bool pointer_pressed() const { return pointer_pressed_; }

  // --- What the mouse does, for the page's scripts
  // Every move, press and release over the page, in order (a move that nobody has read yet is replaced by the next one). The handler is fired when one comes;
  // take_mouse() reads them. (x, y) is a place in the page in CSS pixels, `node` the serial of what is there (0: nothing). A drag goes on outside the control.
  struct MouseInput {
    enum class Kind : uint8_t { Move, Down, Up, Leave, Wheel };
    Kind kind = Kind::Move;
    MouseButton button = MouseButton::None;
    bool left = false, right = false, middle = false;      // what is held after it
    uint8_t modifiers = 0, clicks = 1;                     // modifier:: bits; the how manieth press in a row
    uint32_t node = 0;
    int32_t x = 0, y = 0;
    int32_t wheel = 0, wheel_x = 0;                        // a Wheel: the way it turned (up is positive) or was pushed (right is positive) ...
    bool waits = false;                                    // ... and whether nothing has scrolled yet: whoever reads it calls wheel_scroll() if the page lets it
    int32_t view_x = 0, view_y = 0;                        // where in the control
  };
  // What the page does about the wheel: nothing (0), its scripts hear of it (1), or they may prevent the scrolling, which then waits for them (2).
  void set_wheel_interest(uint8_t interest) { UiGuard lock(this); wheel_interest_ = interest; }
  // Scrolls what is at a place in the control (a box that scrolls, or the page) as the wheel does: `wheel` notches up, `wheel_x` to the right.
  void wheel_scroll(int32_t x, int32_t y, int32_t wheel, int32_t wheel_x);
  void on_mouse_input(Handler handler) { UiGuard lock(this); mouse_handler_ = handler; }
  bool take_mouse(MouseInput* out);
  // The page took the press that is going on for itself (preventDefault() of mousedown): it selects no text.
  void drop_press();

  // --- Clicks on the page itself
  // Fires when the pointer is pressed and released on the same piece of text that came from a node of the page (Run::node); clicked_node() is that node's
  // serial and clicked_x() / clicked_y() are where, in the page (columns * 8, lines * 16). With such a handler, links are followed by whoever handles it.
  void on_node_clicked(Handler handler) { UiGuard lock(this); node_handler_ = handler; }
  uint32_t clicked_node() const { return clicked_node_; }
  int32_t clicked_x() const { return clicked_x_; }
  int32_t clicked_y() const { return clicked_y_; }
  // Fires when the number of columns or rows that fit changes (the window was resized), also the first time it is known.
  void on_resized(Handler handler) { UiGuard lock(this); resize_handler_ = handler; }
  // Fires when the page is scrolled (the wheel, the scroll bars, the keys or scroll_to()); scroll_x() and scroll_y() are where it is now.
  void on_scrolled(Handler handler) { UiGuard lock(this); scroll_handler_ = handler; }

  // --- Boxes on the page that scroll by themselves (PagePicture::scroll_areas)
  // The wheel over one scrolls it as long as it can go that way (the page then), its scroll bars can be dragged and clicked, and the keys scroll the one that
  // was clicked last (or the largest, on a page that does not scroll itself). The page has to be drawn again for that: the handler fires, and
  // take_area_scroll() says which box goes where, in CSS pixels.
  void on_area_scrolled(Handler handler) { UiGuard lock(this); area_handler_ = handler; }
  bool take_area_scroll(uint32_t* node, int32_t* x, int32_t* y);

  // Who draws the pictures, videos and canvases (nullptr: they are left blank). The painter is asked while the view paints, so it must be taken away
  // (nullptr) before it goes. After a click on an object, clicked_object() is its kind and clicked_local_x() / _y() and clicked_width() / _height() say where
  // in its rectangle.
  void set_object_painter(browser::IObjectPainter* painter) {
    UiGuard lock(this);
    objects_ = painter;
    raster_.set_object_painter(painter);   // (waits for a drawing in progress: the old painter is not used once this returns)
    ++content_version_;
    invalidate();
  }
  // What the object painter draws changed. invalidate_objects(): only the pictures of these elements (the serials of their Object entries in the
  // picture: a video's new frame), so only where they are is drawn again; invalidate_page(): anything (a picture loaded), the whole page is drawn again.
  // The page is drawn on a thread of its own (PageRasterizer: a page that takes long to draw holds up nothing else; without threads it is drawn while
  // the window paints) and kept between frames as a picture of its own (where the renderer can: IRenderer2D::begin_retained), so a video playing in a
  // big page costs its own rectangle each frame, not the page.
  void invalidate_objects(ArrayView<const uint32_t> nodes);
  void invalidate_page() {
    UiGuard lock(this);
    ++content_version_;
    invalidate();
  }
  uint8_t clicked_object() const { return clicked_object_; }
  int32_t clicked_local_x() const { return clicked_local_x_; }
  int32_t clicked_local_y() const { return clicked_local_y_; }
  uint32_t clicked_width() const { return clicked_w_; }
  uint32_t clicked_height() const { return clicked_h_; }

  // --- Keys for the page's forms
  // With a capture mode, keys go to the page (a control being typed in) before the view scrolls with them: kCaptureTab takes Tab only (it focuses the first
  // control), kCaptureAll takes every key but those held with Control or Alt (save those that edit a field, open its list or resize it). A taken key is queued and the handler fired; take_key() reads the queue, and
  // scroll_key() does what the view does with a key that the page did not want.
  // kCaptureHeard is for a page that listens for keys while nothing in it has the focus: like kCaptureAll, but Ctrl+A and Ctrl+C stay the view's.
  enum : uint8_t { kCaptureNone = 0, kCaptureTab = 1, kCaptureAll = 2, kCaptureHeard = 3 };
  void on_key_pressed(Handler handler) { UiGuard lock(this); key_handler_ = handler; }
  void set_capture_keys(uint8_t mode) { UiGuard lock(this); capture_ = mode; }
  bool take_key(KeyArgs* out);
  bool scroll_key(const KeyArgs& args);

  // --- View
  uint32_t line_count() const { return layout_.line_count(); }
  uint32_t visible_lines() const { return rows_; }
  uint32_t columns() const { return layout_.columns(); }
  uint32_t scroll_line() const { return top_; }
  void scroll_to_line(uint32_t line);
  void scroll_by(int32_t lines);

  bool focusable() const override { return true; }
  void layout() override;
  void paint(Painter& painter) override;
  void on_mouse_wheel(const MouseArgs& args) override;
  void on_mouse_wheel_x(const MouseArgs& args) override;
  bool scrolls_sideways() const override { return picture_mode_; }
  void on_mouse_down(const MouseArgs& args) override;
  void on_mouse_move(const MouseArgs& args) override;
  void on_mouse_up(const MouseArgs& args) override;
  void on_mouse_leave() override;
  CursorShape cursor_shape(int32_t x, int32_t y) const override;
  bool on_key(const KeyArgs& args) override;
  void describe(ControlDescription* out) const override;
  void reveal_part(uint32_t key) override;

 protected:
  Size default_size() const override { return {320, 200}; }

 private:
  // Scroll areas, in pixels of the picture.
  int32_t area_bar() const { return paint::kScrollBarThickness * static_cast<int32_t>(picture_zoom()) / 100; }
  paint::ScrollOffset origin_of(const paint::ScrollArea& a) const { return a.fixed ? paint::ScrollOffset() : scroll_; }      // the place in its coordinates of the top left of the control
  paint::ScrollArea* area_of(uint32_t node);
  paint::ScrollArea* area_at(int32_t x, int32_t y, bool bar, bool* vertical);   // the innermost one (whose scroll bar is) at a place of the control
  bool is_in_area(uint32_t node, uint32_t area) const;                            // is that element inside that one?
  bool move_area(paint::ScrollArea* area, int32_t x, int32_t y);                  // false: it is there already
  bool scroll_area_by(int32_t x, int32_t y, int32_t across, int32_t down);   // (one of them is 0)
  void turn_wheel(const MouseArgs& args);
  bool area_key(const KeyArgs& args);
  bool press_area_bar(int32_t x, int32_t y);
  void drag_area_bar(int32_t x, int32_t y);
  static int32_t to_css(int32_t pixels, uint32_t zoom) { return zoom == 100 ? pixels : static_cast<int32_t>(int64_t{pixels} * 100 / zoom); }
  uint32_t picture_zoom() const { return picture_ ? picture_->zoom : zoom_; }
  int32_t from_css(int32_t y) const {      // (rounded up, so that scroll_x() and scroll_y() give the same again)
    const uint32_t zoom = picture_zoom();
    if (zoom != 100 && y < 0) return y <= -(INT32_MAX / 4) ? -(INT32_MAX / 4) : -static_cast<int32_t>((int64_t{-y} * zoom + 99) / 100);
    return zoom == 100 || y == 0 ? y : y >= INT32_MAX / 4 ? INT32_MAX / 4 : static_cast<int32_t>((int64_t{y} * zoom + 99) / 100);
  }
  // The same in pixels of the screen.
  void scroll_to_pixel(paint::ScrollOffset to);
  void scroll_to_row(int32_t y) { scroll_to_pixel({scroll_.x, y}); }
  void scroll_by_y(int32_t dy) { scroll_to_row(scroll_.y + dy); }
  void scroll_by_x(int32_t dx) { scroll_to_pixel({scroll_.x + dx, scroll_.y}); }
  paint::ScrollOffset furthest() const;   // how far the picture goes
  int32_t leftmost() const { return wide_ && picture_ ? picture_->left() : 0; }   // ... to the left: 0 or less
  void settle_bars();   // does the page need a scroll bar along the bottom? Tells the page its size when that changed.
  // The text of the picture on show (made when it is first wanted); nullptr: there is none.
  PageText* page_text();
  TextRange selection() const { return anchor_ < caret_ ? TextRange{anchor_, caret_} : TextRange{caret_, anchor_}; }
  void select(uint32_t anchor, uint32_t caret);
  bool text_position(int32_t x, int32_t y, uint32_t* position);      // a point of this control
  bool selects_at(int32_t x, int32_t y) const;                       // does a press there begin a selection?
  void drag_selection(int32_t x, int32_t y);
  bool selection_key(const KeyArgs& args);
  void reveal(TextRange range);
  void reveal_area(const paint::IRect& area);
  void search_page();      // found_ from find_words_
  void go_to_found(uint64_t index);
  void paint_marks(graphics::IRenderer2D& r, const Painter& painter, int32_t left, int32_t top, uint32_t paper);
  void measure();       // columns_, rows_ and the scroll bar from the size, and the layout when it is stale
  void sync_scroll_bar();
  bool locate(int32_t x, int32_t y, uint32_t* line, uint32_t* column) const;
  int32_t link_index_at(int32_t x, int32_t y) const;
  uint32_t node_at(int32_t x, int32_t y) const;
  // The object under a point: its piece, the rectangle on screen it is shown in (relative to the view).
  bool object_at(int32_t x, int32_t y, uint32_t* piece, int32_t* ox, int32_t* oy) const;
  void set_hover(int32_t link);
  void set_hover_node(uint32_t link_node);
  // Something on the page that can be clicked or typed in (describe()).
  struct PageElement {
    explicit PageElement(allocators::IAllocator& allocator) : name(allocator), text(allocator) {}
    uint32_t node = 0;         // its serial
    StringView kind;
    String name, text;
    paint::IRect area;         // page coordinates
    bool fixed = false;        // it stays where it is in the window when the page scrolls
  };
  bool page_elements(List<PageElement>* elements, String* text) const;
  bool hit(int32_t x, int32_t y, paint::HitResult* result) const;   // the picture's thing at a point of this control
  static void scroll_changed(void* self, Control&);
  // The page into the retained layer: all of `layer` (frame coordinates) when `full`, else where the changed objects are; false if the renderer
  // keeps no layers (then paint() draws the page straight onto the frame).
  bool update_layer(graphics::IRenderer2D& r, const graphics::Rect2D& layer, int32_t left, int32_t top, uint32_t paper, bool full);
  // The page from the drawing thread: asks for a drawing when something changed, and lays what it finished on the frame. False if there is no
  // drawing thread (then the page is drawn here).
  bool paint_from_thread(graphics::IRenderer2D& r, const graphics::Rect2D& layer, uint32_t paper);
  static void raster_ready(void* self);

  SharedPointer<browser::PagePicture> picture_;   // (shared with the drawing thread, which may still be drawing the one before)
  // The retained layer: its key (unique to this view), the content it holds (content_version_ and scroll_ when drawn), and the objects that changed since.
  uint64_t layer_key_ = 0;
  uint64_t content_version_ = 1, drawn_version_ = 0;
  paint::ScrollOffset drawn_scroll_;
  static constexpr uint32_t kMaxChangedObjects = 16;
  uint32_t changed_objects_[kMaxChangedObjects] = {};
  uint32_t changed_object_count_ = 0;
  // The drawing thread and what was last asked of it.
  PageRasterizer raster_;
  bool raster_tried_ = false, layers_unsupported_ = false;
  uint64_t asked_version_ = 0;
  paint::ScrollOffset asked_scroll_;
  uint32_t asked_w_ = 0, asked_h_ = 0;
  List<paint::ScrollArea> areas_;      // the picture's, with where the user has moved them since
  struct AreaRequest {
    uint32_t node = 0;
    int32_t x = 0, y = 0;
  };
  List<AreaRequest> area_requests_;
  Handler area_handler_;
  uint32_t key_area_ = 0;              // the element whose box the keys scroll (0: none was clicked)
  uint32_t drag_area_ = 0;             // the one whose scroll bar is held ...
  bool drag_vertical_ = false;
  int32_t drag_grab_ = 0;              // ... and how far into the thumb
  UniquePointer<font::FontSet> fonts_;   // the painter's fonts (made with the first picture): the page was measured with another set, on another thread
  bool picture_mode_ = false;
  uint32_t zoom_ = 100;
  PageText text_;
  bool text_made_ = false;
  uint32_t anchor_ = 0, caret_ = 0;      // the selection, as places in the text
  bool pressed_text_ = false, selecting_ = false;
  int32_t press_x_ = 0, press_y_ = 0;
  uint64_t press_time_ = 0;
  const uint64_t* clock_ = nullptr;
  String find_words_, fallback_;         // (fallback_: the clipboard when the window has none)
  List<TextRange> found_;
  uint64_t found_at_ = 0;
  Handler selection_handler_;
  paint::ScrollOffset scroll_;
  bool wide_ = false;            // the page is wider than the view: there is a scroll bar along the bottom ...
  uint8_t wide_flips_ = 0;       // ... and how often that changed since the view got its size (a page can be wide only as long as there is no bar)
  uint32_t settled_w_ = 0, settled_h_ = 0;
  int32_t viewport_w_ = 1, viewport_h_ = 1, notified_w_ = 0, notified_h_ = 0;
  uint32_t hovered_link_node_ = 0;
  int32_t cursor_x_ = -1, cursor_y_ = -1;
  UniquePointer<browser::HtmlDocument> document_;
  browser::PageLayout layout_;
  ScrollBar scroll_bar_, across_bar_;
  uint32_t rows_ = 1, top_ = 0;
  bool stale_ = true, syncing_ = false;
  int32_t hover_ = -1, press_link_ = -1;
  String clicked_link_, hovered_link_, hovered_base_;
  uint32_t pointer_node_ = 0;
  bool pointer_pressed_ = false;
  Handler pointer_handler_;
  void set_pointer(uint32_t node, bool pressed);
  static constexpr uint32_t kMouseQueue = 32;
  uint8_t wheel_interest_ = 0;
  MouseInput mouse_queue_[kMouseQueue];
  uint32_t mouse_first_ = 0, mouse_count_ = 0;
  bool left_ = false, right_ = false, middle_ = false;      // the buttons held
  uint64_t down_time_ = 0;                                  // the last press: when, where, and the how manieth in a row
  int32_t down_x_ = 0, down_y_ = 0;
  uint8_t down_clicks_ = 0;
  Handler mouse_handler_;
  void note_mouse(MouseInput::Kind kind, const MouseArgs& args);
  Handler link_handler_, hover_handler_, node_handler_, resize_handler_, key_handler_, scroll_handler_;
  uint8_t capture_ = kCaptureNone, queued_ = 0;
  KeyArgs queue_[16];
  uint32_t press_node_ = 0, clicked_node_ = 0, notified_columns_ = 0, notified_rows_ = 0;
  browser::IObjectPainter* objects_ = nullptr;
  uint8_t clicked_object_ = 0;
  int32_t clicked_local_x_ = 0, clicked_local_y_ = 0;
  uint32_t clicked_w_ = 0, clicked_h_ = 0;
  int32_t clicked_x_ = 0, clicked_y_ = 0;
};

}  // namespace gui
