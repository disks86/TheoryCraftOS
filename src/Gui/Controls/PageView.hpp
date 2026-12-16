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

  // --- The page as pixels (what the browser uses). Shows a picture made by browser::Page::render_picture(): it is drawn at its size in CSS pixels, scrolls by
  // pixels, and what is under the pointer is found in it. Showing a picture replaces the document, and the other way round. The picture is laid out for
  // viewport_width() (the control's width less the scroll bar), which fires the resize handler whenever it or viewport_height() changes.
  void set_picture(UniquePointer<browser::PagePicture> picture, bool keep_scroll = false);
  const browser::PagePicture* picture() const { return picture_.get(); }
  bool shows_picture() const { return picture_mode_; }
  int32_t viewport_width() const { return viewport_w_; }
  int32_t viewport_height() const { return viewport_h_; }
  int32_t scroll_y() const { return scroll_y_; }
  void scroll_to_y(int32_t y);
  void scroll_by_y(int32_t dy);
  // The serial of the link element the pointer is on or that was clicked (0: none).
  uint32_t hovered_link_node() const { return hovered_link_node_; }

  // --- Links
  void on_link_clicked(Handler handler) { UiGuard lock(this); link_handler_ = handler; }
  StringView clicked_link() const { return clicked_link_.view(); }
  // Fires when the pointer moves on to or off a link; hovered_link() is where it leads ("" off a link).
  void on_hover_changed(Handler handler) { UiGuard lock(this); hover_handler_ = handler; }
  StringView hovered_link() const { return hovered_link_.view(); }
  // Where the link at a point of this control leads (false if there is none there).
  bool link_at(int32_t x, int32_t y, String* target) const;

  // Fires when the pointer moves on to another node of the page (or is pressed or released on it); pointer_node() is its serial (0 off every node).
  void on_pointer_changed(Handler handler) { UiGuard lock(this); pointer_handler_ = handler; }
  uint32_t pointer_node() const { return pointer_node_; }
  bool pointer_pressed() const { return pointer_pressed_; }

  // --- Clicks on the page itself
  // Fires when the pointer is pressed and released on the same piece of text that came from a node of the page (Run::node); clicked_node() is that node's
  // serial and clicked_x() / clicked_y() are where, in the page (columns * 8, lines * 16). With such a handler, links are followed by whoever handles it.
  void on_node_clicked(Handler handler) { UiGuard lock(this); node_handler_ = handler; }
  uint32_t clicked_node() const { return clicked_node_; }
  int32_t clicked_x() const { return clicked_x_; }
  int32_t clicked_y() const { return clicked_y_; }
  // Fires when the number of columns or rows that fit changes (the window was resized), also the first time it is known.
  void on_resized(Handler handler) { UiGuard lock(this); resize_handler_ = handler; }
  // Fires when the page is scrolled (the wheel, the scroll bar, the keys or scroll_to_y()); scroll_y() is where it is now.
  void on_scrolled(Handler handler) { UiGuard lock(this); scroll_handler_ = handler; }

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
  // control), kCaptureAll takes every key but those held with Control or Alt. A taken key is queued and the handler fired; take_key() reads the queue, and
  // scroll_key() does what the view does with a key that the page did not want.
  enum : uint8_t { kCaptureNone = 0, kCaptureTab = 1, kCaptureAll = 2 };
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
  void on_mouse_wheel(const MouseArgs& args) override { scroll_by(args.wheel > 0 ? -3 : args.wheel < 0 ? 3 : 0); }
  void on_mouse_down(const MouseArgs& args) override;
  void on_mouse_move(const MouseArgs& args) override;
  void on_mouse_up(const MouseArgs& args) override;
  void on_mouse_leave() override;
  bool on_key(const KeyArgs& args) override;
  void describe(ControlDescription* out) const override;
  void reveal_part(uint32_t key) override;

 protected:
  Size default_size() const override { return {320, 200}; }

 private:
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
  // The retained layer: its key (unique to this view), the content it holds (content_version_ and scroll_y_ when drawn), and the objects that changed since.
  uint64_t layer_key_ = 0;
  uint64_t content_version_ = 1, drawn_version_ = 0;
  int32_t drawn_scroll_ = 0;
  static constexpr uint32_t kMaxChangedObjects = 16;
  uint32_t changed_objects_[kMaxChangedObjects] = {};
  uint32_t changed_object_count_ = 0;
  // The drawing thread and what was last asked of it.
  PageRasterizer raster_;
  bool raster_tried_ = false, layers_unsupported_ = false;
  uint64_t asked_version_ = 0;
  int32_t asked_scroll_ = 0;
  uint32_t asked_w_ = 0, asked_h_ = 0;
  UniquePointer<font::FontSet> fonts_;   // the painter's fonts (made with the first picture): the page was measured with another set, on another thread
  bool picture_mode_ = false;
  int32_t scroll_y_ = 0, viewport_w_ = 1, viewport_h_ = 1, notified_w_ = 0, notified_h_ = 0;
  uint32_t hovered_link_node_ = 0;
  int32_t cursor_x_ = -1, cursor_y_ = -1;
  UniquePointer<browser::HtmlDocument> document_;
  browser::PageLayout layout_;
  ScrollBar scroll_bar_;
  uint32_t rows_ = 1, top_ = 0;
  bool stale_ = true, syncing_ = false;
  int32_t hover_ = -1, press_link_ = -1;
  String clicked_link_, hovered_link_;
  uint32_t pointer_node_ = 0;
  bool pointer_pressed_ = false;
  Handler pointer_handler_;
  void set_pointer(uint32_t node, bool pressed);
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
