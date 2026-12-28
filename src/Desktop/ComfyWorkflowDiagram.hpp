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
#pragma once
#include "Ai/ComfyUI.hpp"
#include "Gui/Control.hpp"
#include "Gui/Controls/ScrollBar.hpp"

namespace desktop {

class ComfyWorkflowDiagram : public gui::Control {
 public:
  static constexpr int32_t kBorder = 2, kWheelStep = 48;

  explicit ComfyWorkflowDiagram(allocators::IAllocator& allocator);

  // The diagram to show (owned by the caller; must outlive the control or the next set_diagram). Clears the selection and scrolls to the start.
  void set_diagram(const ai::ComfyDiagram* diagram);
  const ai::ComfyDiagram* diagram() const { return diagram_; }
  uint32_t node_count() const { return diagram_ ? static_cast<uint32_t>(diagram_->nodes.count()) : 0; }
  int32_t selected_node() const { return selected_; }
  // Selects a node (index < 0: none), scrolls it into view and fires on_selection_changed.
  bool select_node(int32_t index);
  void clear_selection() { (void)select_node(-1); }
  void on_selection_changed(gui::Handler handler) { gui::UiGuard lock(this); selection_handler_ = handler; }
  // Where a node is in this control's coordinates (for tests and for scrolling into view).
  gui::Rect2D node_rect(uint32_t index) const;
  // The node under a point of this control, or -1.
  int32_t node_at(int32_t x, int32_t y) const;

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
  static void vertical_changed(void* self, gui::Control&);
  static void horizontal_changed(void* self, gui::Control&);
  int32_t max_scroll_x() const;
  int32_t max_scroll_y() const;

  const ai::ComfyDiagram* diagram_ = nullptr;
  gui::ScrollBar vscroll_, hscroll_;
  gui::Handler selection_handler_;
  int32_t selected_ = -1;
  int32_t scroll_x_ = 0, scroll_y_ = 0;
  int32_t view_w_ = 0, view_h_ = 0;
  bool show_v_ = false, show_h_ = false, syncing_ = false;
  bool dragging_ = false;
  int32_t drag_x_ = 0, drag_y_ = 0, drag_scroll_x_ = 0, drag_scroll_y_ = 0;
};

}  // namespace desktop
