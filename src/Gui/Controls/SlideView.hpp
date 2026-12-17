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

// The slide editor of a presentation program: one slide of a presentation (Presentation/Deck.hpp) shown on a desk, as large as fits or
// at a zoom, with its shapes selected, moved, sized, made and removed, and their text edited in place. What is on screen is what the
// slide show and the printer draw (Presentation/SlidePainter.hpp).
//
// The view is in one of two states. With a shape selected (or nothing), keys and the mouse work on shapes; while a shape's text is
// edited, they work on the text, as in a document.
//
// Shapes, keyboard: Tab and Shift+Tab select the next and the previous shape. The arrows move the selected shape (with Ctrl in small
// steps, with Shift they size it). Enter or F2 edits its text (all of it selected); typing starts editing at the end of the text.
// Delete or Backspace removes it. Ctrl+X/C/V cut, copy and paste it, Ctrl+D makes a copy next to it. Escape drops the selection (or
// puts a drawing tool away). Page Up and Page Down show the slide before and after. Ctrl+Z undoes, Ctrl+Y or Ctrl+Shift+Z redoes.
// Shapes, mouse: a click selects the shape under the pointer, a drag moves it, a drag of one of its handles sizes it; a click on the
// selected shape edits its text. With a drawing tool (set_tool) a drag makes a shape of that size and a click one of the usual size.
//
// Text: the keys of the word processor's page view (Gui/Controls/DocumentView.hpp) - arrows, Home, End, with Ctrl by words and
// paragraphs, Shift to select, Enter for a paragraph and Shift+Enter for a line, Tab at the start of a list item to indent it,
// Ctrl+B/I/U, the clipboard keys. Escape ends the editing and leaves the shape selected. A click places the caret, a drag selects, a
// double click selects a word and a third the paragraph.
//
// Every change is one undo step of the presentation; typing that goes on in one shape is one step.
#pragma once
#include "Gui/Control.hpp"
#include "Gui/Controls/ContextMenu.hpp"
#include "Gui/Controls/ScrollBar.hpp"
#include "Presentation/Deck.hpp"
#include "Presentation/SlidePainter.hpp"

namespace gui {

// What a press on the slide does: selects and moves shapes, or makes a new one.
enum class SlideTool : uint8_t { Select, TextBox, Rectangle, Ellipse, Line };

class SlideView : public Control {
 public:
  using Position = wordprocessor::Position;
  using Range = wordprocessor::Range;
  using Status = wordprocessor::Status;
  using TextStyle = wordprocessor::TextStyle;
  using ParagraphStyle = wordprocessor::ParagraphStyle;

  static constexpr int32_t kBorder = 2, kMargin = 12;      // the bevel, and the desk left free around a slide that is fitted
  static constexpr int32_t kHandle = 7;                    // pixels: a handle's side
  static constexpr int32_t kDragSlack = 3;                 // pixels the pointer moves before a press becomes a drag
  static constexpr int32_t kNudge = 144, kFineNudge = 15;  // twips an arrow key moves a shape
  static constexpr int32_t kPasteOffset = 240;             // twips a pasted copy stands from its original
  static constexpr uint64_t kDoubleClickUs = 500000;
  static constexpr uint32_t kHint = 0xFF808080;            // "Click to add title", the selection frame: read on any background
  static constexpr uint32_t kHandleFill = 0xFFFFFFFF, kHandleEdge = 0xFF000000;

  // The deck and the fonts must outlive the view.
  SlideView(allocators::IAllocator& allocator, presentation::Deck& deck, font::FontSet& fonts);

  // --- What is shown
  const presentation::Deck& deck() const { return deck_; }
  uint32_t slide_index() const { return slide_; }
  // Shows another slide (the last one for an index past it). The selection is dropped.
  void show_slide(uint32_t index);
  // The deck was changed from outside (another file was read into it, slides were added, removed or moved): the view makes sure of its
  // slide and drops the selection.
  void deck_changed();

  // --- The selection
  // The id of the selected shape (0: none), and the shape itself.
  uint32_t selected_id() const { return selected_; }
  const presentation::Shape* selected() const;
  void select_shape(uint32_t id);
  bool editing() const { return editing_; }
  // Starts editing the selected shape's text (all of it selected, or the caret at its end). False if there is no shape with text selected.
  bool begin_text_edit(bool select_all = true);
  void end_text_edit();
  Position caret() const { return caret_; }
  Range text_selection() const;
  bool has_text_selection() const { return editing_ && !(anchor_ == caret_); }

  // --- Making shapes
  SlideTool tool() const { return tool_; }
  void set_tool(SlideTool tool);
  // A shape of the usual size in the middle of the slide, selected (a text box: edited). False if it could not be made.
  bool insert_shape(presentation::ShapeKind kind);
  // The picture, as large as it is (but no larger than the slide), in the middle.
  bool insert_picture(const SharedPointer<const presentation::Picture>& picture);

  // --- Editing. While text is edited these work on the text, otherwise on the selected shape.
  bool can_copy() const { return editing_ ? has_text_selection() : selected_ != 0; }
  bool can_paste() const;
  bool copy_selection();
  bool cut_selection();
  void paste();
  // Removes the selected text, or the selected shape.
  void delete_selection();
  // A copy of the selected shape, next to it.
  bool duplicate();
  // All the text of the shape (editing starts if it has not).
  void select_all();
  bool can_undo() const { return deck_.can_undo(); }
  bool can_redo() const { return deck_.can_redo(); }
  void undo();
  void redo();
  // Types `text` at the caret (over the selection); editing starts if a shape with text is selected.
  bool insert_text(StringView text);

  // --- The selected shape
  bool can_bring_to_front() const;
  bool can_send_to_back() const;
  void bring_to_front();
  void send_to_back();
  // 0xAARRGGBB; alpha 0 takes the fill or the outline away.
  void set_fill(uint32_t color);
  void set_line(uint32_t color);
  // A point (20 twips) thicker or thinner per step.
  void change_line_width(int32_t steps);
  void set_anchor(presentation::Anchor anchor);

  // --- The slide
  // With `every_slide`, all slides get it, as one undo step.
  void set_background(uint32_t color, bool every_slide);
  void set_transition(presentation::Transition transition, bool every_slide);

  // --- Formatting text: of the text selection while editing, of all the text of the selected shape otherwise.
  bool has_text_target() const;
  // The style at the caret or of the selection; `*same` gets the wordprocessor::text_mask bits that hold for all of it.
  TextStyle text_style(uint32_t* same = nullptr) const;
  void set_text_style(uint32_t mask, const TextStyle& style);
  void toggle(uint8_t flag);   // TextStyle::kBold ...: off if all of the selection has it, on otherwise
  ParagraphStyle paragraph_style(uint32_t* same = nullptr) const;
  void set_paragraph_style(uint32_t mask, const ParagraphStyle& style);
  void change_indent(int32_t steps);

  // --- The view
  // The zoom the slide is drawn at, in percent of 96 dots to the inch.
  uint32_t zoom() const { return shown_zoom_; }
  // True while the slide is as large as fits.
  bool fitted() const { return zoom_ == 0; }
  // 0: as large as fits.
  void set_zoom(uint32_t percent);
  // The time (microseconds) double clicks are measured with; read on every click.
  void set_clock(const uint64_t* now_us) { UiGuard lock(this); clock_ = now_us; }
  // Fired when the presentation changed / the selection, the caret, the tool or the zoom changed / another slide is shown (by the view's
  // own doing: Page Up and Down, undo) / a change failed.
  void on_changed(Handler handler) { UiGuard lock(this); changed_ = handler; }
  void on_selection_changed(Handler handler) { UiGuard lock(this); moved_ = handler; }
  void on_slide_changed(Handler handler) { UiGuard lock(this); slide_changed_ = handler; }
  void on_failed(Handler handler) { UiGuard lock(this); failed_ = handler; }
  Status last_failure() const { return last_failure_; }

  // --- Geometry, in the control's coordinates
  Rect2D body_rect() const;
  Rect2D slide_rect() const;
  // Of a shape of the slide shown (empty if there is none with that id).
  Rect2D shape_rect(uint32_t id) const;
  // Where the caret is drawn (empty unless text is edited).
  Rect2D caret_rect();
  // The id of the topmost shape at a point (0: none).
  uint32_t shape_at(int32_t x, int32_t y) const;

  bool focusable() const override { return true; }
  bool shows_caret() const override { return focused() && enabled() && editing_; }
  void layout() override;
  void paint(Painter& painter) override;
  void on_mouse_down(const MouseArgs& args) override;
  void on_mouse_move(const MouseArgs& args) override;
  void on_mouse_up(const MouseArgs& args) override;
  void on_mouse_wheel(const MouseArgs& args) override;
  void on_mouse_wheel_x(const MouseArgs& args) override { if (hscroll_.visible()) hscroll_.on_mouse_wheel_x(args); }
  bool scrolls_sideways() const override { return hscroll_.visible(); }
  bool on_key(const KeyArgs& args) override;
  void on_focus_changed(bool focused) override;
  void prepare_context_menu(int32_t x, int32_t y) override;
  CursorShape cursor_shape(int32_t x, int32_t y) const override;
  ContextMenu& context_menu_for_test() { return context_; }
  void describe(ControlDescription* out) const override;

 protected:
  Size default_size() const override { return {480, 320}; }

 private:
  enum class Drag : uint8_t { None, Pending, Move, Size, Create, Text };
  // The handles of a shape, clockwise from the top left corner. A line has two: its start (TopLeft) and its end (BottomRight).
  enum Handle : int8_t { kNoHandle = -1, kTopLeft, kTop, kTopRight, kRight, kBottomRight, kBottom, kBottomLeft, kLeft, kHandleCount };

  const presentation::Slide& slide() const { return deck_.slide(slide_); }
  presentation::Shape* mutable_shape(presentation::SlideEdit& edit) { return edit.slide().find(selected_); }
  int32_t slide_x() const;           // of the slide's left edge, in the control
  int32_t slide_y() const;
  int32_t slide_width() const { return presentation::SlidePainter::to_pixels(deck_.width(), shown_zoom_); }
  int32_t slide_height() const { return presentation::SlidePainter::to_pixels(deck_.height(), shown_zoom_); }
  int32_t to_twips_x(int32_t x) const { return presentation::SlidePainter::to_twips(int64_t{x} - slide_x(), shown_zoom_); }
  int32_t to_twips_y(int32_t y) const { return presentation::SlidePainter::to_twips(int64_t{y} - slide_y(), shown_zoom_); }
  Rect2D box_rect(const presentation::Box& box) const;
  Rect2D handle_rect(const presentation::Shape& shape, const presentation::Box& box, bool flip_h, bool flip_v, int32_t handle) const;
  int32_t handle_at(int32_t x, int32_t y) const;
  void update_zoom();
  void update_scroll_bars();
  void changed();                    // the presentation changed
  void moved();                      // the selection or the caret did
  void fail(Status status);
  void drop_selection();
  // --- Shapes
  void commit_box(const presentation::Box& box, bool flip_h, bool flip_v);
  void nudge(int32_t dx, int32_t dy, bool size);
  void cycle(int32_t direction);
  presentation::Box default_box(presentation::ShapeKind kind) const;
  bool add_shape(presentation::ShapeKind kind, const presentation::Box& box, bool flip_h, bool flip_v);
  void delete_shape();
  bool paste_shape(const presentation::Shape& source, bool offset);
  void drag_to(int32_t x, int32_t y);
  // --- Text
  const wordprocessor::Document* document() const;
  presentation::SlidePainter::TextFrame text_frame();
  bool edit_text(Range range, StringView text, wordprocessor::EditKind kind);
  void after_text_change();
  void move_caret(Position position, bool extend, bool keep_column = false);
  void move_vertically(int32_t lines, bool extend);
  void erase_backwards(bool word);
  Position position_at(int32_t x, int32_t y);
  bool text_key(const KeyArgs& args);
  bool shape_key(const KeyArgs& args);
  void text_press(const MouseArgs& args);
  Range formatting_range() const;
  void build_context_menu();
  static void opening(void* self, Control&) { static_cast<SlideView*>(self)->build_context_menu(); }
  static void scrolled(void* self, Control&);
  static void run_cut(void* self, Control&) { static_cast<SlideView*>(self)->cut_selection(); }
  static void run_copy(void* self, Control&) { static_cast<SlideView*>(self)->copy_selection(); }
  static void run_paste(void* self, Control&) { static_cast<SlideView*>(self)->paste(); }
  static void run_delete(void* self, Control&) { static_cast<SlideView*>(self)->delete_selection(); }
  static void run_front(void* self, Control&) { static_cast<SlideView*>(self)->bring_to_front(); }
  static void run_back(void* self, Control&) { static_cast<SlideView*>(self)->send_to_back(); }

  presentation::Deck& deck_;
  presentation::SlidePainter painter_;
  uint32_t slide_ = 0;
  uint32_t selected_ = 0;
  bool editing_ = false;
  SlideTool tool_ = SlideTool::Select;
  // The text being edited.
  Position caret_, anchor_;
  int32_t wanted_x_ = -1;            // 26.6: where Up and Down aim for (-1: where the caret is)
  TextStyle pending_style_;          // what is typed next is in this style (set without a selection)
  bool has_pending_ = false;
  Status last_failure_ = Status::Ok;
  // The view.
  uint32_t zoom_ = 0, shown_zoom_ = 100;
  int32_t scroll_x_ = 0, scroll_y_ = 0;
  bool show_h_ = false, show_v_ = false, syncing_ = false;
  ScrollBar vscroll_, hscroll_;
  // The drag in progress.
  Drag drag_ = Drag::None;
  int32_t drag_handle_ = kNoHandle;
  int32_t press_x_ = 0, press_y_ = 0;
  bool press_edits_ = false;         // the press was on the shape that was selected already: released without a drag, its text is edited
  presentation::Box drag_start_, drag_box_;
  bool drag_flip_h_ = false, drag_flip_v_ = false;
  Handler changed_, moved_, slide_changed_, failed_;
  const uint64_t* clock_ = nullptr;
  uint64_t last_click_us_ = 0;
  Position last_click_;
  uint32_t click_count_ = 0;
  // The clipboard: the text other programs get, and what it was copied from for a paste back into a slide view.
  presentation::Slide clip_shapes_;      // (holds the one copied shape)
  wordprocessor::Document clip_text_;    // the copied text with its formatting
  String clip_shape_key_, clip_text_key_, clipboard_fallback_;
  ContextMenu context_;
  MenuItem *cut_item_ = nullptr, *copy_item_ = nullptr, *paste_item_ = nullptr, *delete_item_ = nullptr, *front_item_ = nullptr, *back_item_ = nullptr;
};

}  // namespace gui
