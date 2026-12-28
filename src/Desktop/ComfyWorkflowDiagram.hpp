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

// The node diagram of a ComfyUI workflow, drawn the way ComfyUI draws one: a dark canvas, colored group panels with a header, node boxes with a
// colored title bar and their values in dark fields, and curved wires from node to node. A node is selected with a click or the arrow keys; the
// canvas is moved by dragging empty space, the wheel, the scroll bars or Page Up / Page Down. on_selection_changed fires when the selection
// changes (selected_node() is -1 when none is selected).
//
// A click on a node's value field edits that value in place in a text box over the field: Enter keeps the text, Escape puts the old value back,
// and moving the focus elsewhere keeps it too. Every change (and a cancel) fires on_edit_changed; changed_parameter() and changed_value() say
// which value changed and its new text. on_edit_started fires when a field starts to be edited. Enter with a node selected edits its first value.
#pragma once
#include "Ai/ComfyUI.hpp"
#include "Gui/Control.hpp"
#include "Gui/Controls/ScrollBar.hpp"
#include "Gui/Controls/TextBox.hpp"

namespace desktop {

// The text box used over a value field: tells the diagram when it loses the keyboard, so the edit ends and the text stays.
class ComfyInlineBox : public gui::TextBox {
 public:
  explicit ComfyInlineBox(allocators::IAllocator& allocator) : gui::TextBox(allocator) {}
  void (*lost_focus)(void* self) = nullptr;
  void* lost_self = nullptr;
  void on_focus_changed(bool gained) override {
    if (!gained && lost_focus) lost_focus(lost_self);
  }
};

class ComfyWorkflowDiagram : public gui::Control {
 public:
  static constexpr int32_t kBorder = 2, kWheelStep = 48;

  explicit ComfyWorkflowDiagram(allocators::IAllocator& allocator);

  // The diagram to show (owned by the caller; must outlive the control or the next set_diagram). Clears the selection and scrolls to the start.
  void set_diagram(ai::ComfyDiagram* diagram);
  const ai::ComfyDiagram* diagram() const { return diagram_; }
  uint32_t node_count() const { return diagram_ ? static_cast<uint32_t>(diagram_->nodes.count()) : 0; }
  int32_t selected_node() const { return selected_; }
  // Selects a node (index < 0: none), scrolls it into view and fires on_selection_changed.
  bool select_node(int32_t index);
  void clear_selection() { (void)select_node(-1); }
  void on_selection_changed(gui::Handler handler) { gui::UiGuard lock(this); selection_handler_ = handler; }
  // Where a node is in this control's coordinates (for tests and for scrolling into view), and where one of its value fields is.
  gui::Rect2D node_rect(uint32_t index) const;
  gui::Rect2D row_rect(uint32_t node_index, uint32_t row_index) const;
  // The node under a point of this control, or -1.
  int32_t node_at(int32_t x, int32_t y) const;

  // --- Editing a value in the diagram
  bool editing() const { return edit_node_ >= 0; }
  int32_t edit_node() const { return edit_node_; }
  uint32_t edit_row() const { return edit_row_; }
  int32_t edit_parameter() const { return edit_parameter_; }
  int32_t changed_parameter() const { return changed_parameter_; }
  StringView changed_value() const { return changed_value_.view(); }
  // Starts editing row `row_index` of a node in place. False if the row is a note or has no value. Enter or Escape finishes an edit in progress.
  bool begin_edit(uint32_t node_index, uint32_t row_index);
  // Ends an edit in progress: keep the text that was typed, or put the old value back.
  void finish_edit(bool keep);
  void on_edit_started(gui::Handler handler) { gui::UiGuard lock(this); edit_started_handler_ = handler; }
  // Fires for every change of the edited value, and when Escape puts the old value back.
  void on_edit_changed(gui::Handler handler) { gui::UiGuard lock(this); edit_changed_handler_ = handler; }

  gui::Point scroll_position() const { return {scroll_x_, scroll_y_}; }
  gui::ScrollBar& vertical_scroll_bar() { return vscroll_; }
  gui::ScrollBar& horizontal_scroll_bar() { return hscroll_; }

  bool focusable() const override { return true; }
  void layout() override;
  void paint(gui::Painter& painter) override;
  void on_mouse_down(const gui::MouseArgs& args) override;
  void on_mouse_move(const gui::MouseArgs& args) override;
  void on_mouse_up(const gui::MouseArgs& args) override;
  void on_mouse_wheel(const gui::MouseArgs& args) override;
  void on_mouse_wheel_x(const gui::MouseArgs& args) override;
  bool scrolls_sideways() const override { return show_h_; }
  bool on_key(const gui::KeyArgs& args) override;
  gui::CursorShape cursor_shape(int32_t x, int32_t y) const override;
  void describe(gui::ControlDescription* out) const override;

 protected:
  gui::Size default_size() const override { return {480, 300}; }

 private:
  void update_scroll_bars();
  void clamp_scroll();
  void sync_scroll_bars();
  void ensure_visible(int32_t index);
  // Moves the selection to the nearest node in a direction (-1, 0 or 1).
  bool move_selection(int32_t dx, int32_t dy);
  bool row_at(int32_t x, int32_t y, int32_t* node_index, uint32_t* row_index) const;
  void place_inline();
  static void vertical_changed(void* self, gui::Control&);
  static void horizontal_changed(void* self, gui::Control&);
  static void inline_changed(void* self, gui::Control&);
  static void inline_lost(void* self);
  int32_t max_scroll_x() const;
  int32_t max_scroll_y() const;

  ai::ComfyDiagram* diagram_ = nullptr;
  gui::ScrollBar vscroll_, hscroll_;
  ComfyInlineBox inline_;
  gui::Handler selection_handler_, edit_started_handler_, edit_changed_handler_;
  String inline_original_, changed_value_;
  int32_t changed_parameter_ = -1;
  int32_t edit_node_ = -1, edit_parameter_ = -1;
  uint32_t edit_row_ = 0;
  bool setting_inline_ = false;
  int32_t selected_ = -1;
  int32_t scroll_x_ = 0, scroll_y_ = 0;
  int32_t view_w_ = 0, view_h_ = 0;
  bool show_v_ = false, show_h_ = false, syncing_ = false;
  bool dragging_ = false;
  int32_t drag_x_ = 0, drag_y_ = 0, drag_scroll_x_ = 0, drag_scroll_y_ = 0;
};

}  // namespace desktop
