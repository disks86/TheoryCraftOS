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

// The base of every GUI element, and the layout engine.
//
// Any control can hold children, which is how windows and panels nest. Bounds
// are relative to the parent's top left. layout() places the children of a
// control inside its client area by their DockStyle, in the order they were
// added: Top/Bottom/Left/Right children take a strip of the area that is left
// (their own height or width, the full length of the other side), a Fill child
// takes what remains, None children keep the bounds they were given. Add Fill
// children last, as later children only get what a Fill child left (nothing).
//
// Ownership: a control does not own its children or free anything; the code that
// creates controls keeps them alive for as long as they are in a tree. Controls
// use a protected, non-virtual destructor like every interface in this OS,
// so they are never deleted through Control*.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Gui/ControlDescription.hpp"
#include "Gui/GuiTypes.hpp"
#include "Gui/Painter.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"

namespace kernel {
class Clipboard;
}

namespace gui {

class Window;
class ContextMenu;

// Threading. The control tree of a Window is protected by one recursive mutex (Window::ui_mutex()):
// painting, input delivery and every public mutator of a control take it, so any thread may call
// the setters (set_text, add, set_bounds, Frame/WindowManager operations, ...) while the window is being
// painted and fed input, with no corruption. Plain getters (text(), bounds(), ...) do not lock and
// return references into live state: from another thread read through Window::locked(). A control that
// is not in a window yet needs no lock (build the tree, then show it).
class UiGuard {
 public:
  explicit UiGuard(const Control* control);
  ~UiGuard();
  UiGuard(const UiGuard&) = delete;
  UiGuard& operator=(const UiGuard&) = delete;

 private:
  kernel::RecursiveMutex* mutex_;
};

class Control {
 public:
  Control(const Control&) = delete;
  Control& operator=(const Control&) = delete;

  // --- Geometry and layout
  const Rect2D& bounds() const { return bounds_; }
  // Absolute placement for DockStyle::None controls; docking overwrites it.
  void set_bounds(const Rect2D& bounds) { UiGuard lock(this); bounds_ = bounds; invalidate(); }
  DockStyle dock() const { return dock_; }
  void set_dock(DockStyle dock) { UiGuard lock(this); dock_ = dock; invalidate(); }
  // The size a docked control asks for (height for Top/Bottom, width for Left/Right). 0 means "use
  // default_size()".
  void set_size(int32_t width, int32_t height) { UiGuard lock(this); size_ = {width, height}; invalidate(); }
  // The smallest size at which the control still shows all of its text (0: no limit). Layouts must not place it smaller.
  virtual Size minimum_size() const { return {0, 0}; }
  Size preferred_size() const {
    const Size d = default_size();
    return {size_.width > 0 ? size_.width : d.width, size_.height > 0 ? size_.height : d.height};
  }
  const Insets& padding() const { return padding_; }
  void set_padding(const Insets& padding) { UiGuard lock(this); padding_ = padding; invalidate(); }
  // The area inside the padding, in this control's coordinates.
  virtual Rect2D client_rect() const;
  // Places the children (and, recursively, theirs).
  virtual void layout();

  // --- Tree
  bool add(Control* child);  // false if it is already in a tree or memory ran out
  bool remove(Control* child);
  Control* parent() const { return parent_; }
  uint32_t child_count() const { return static_cast<uint32_t>(children_.count()); }
  Control* child(uint32_t index) const { return index < children_.count() ? children_[index] : nullptr; }
  // The window this control is in (nullptr while it is not in one). Safe from any thread.
  Window* window() const { return __atomic_load_n(&attached_, __ATOMIC_ACQUIRE); }
  // The system clipboard of the window this control is in (nullptr while it is in none, or the window has none).
  kernel::Clipboard* clipboard() const;
  // Position of this control's top left in window coordinates.
  Point window_origin() const;

  // --- State
  bool visible() const { return visible_; }
  void set_visible(bool v) { UiGuard lock(this); visible_ = v; invalidate(); }
  bool enabled() const { return enabled_; }
  void set_enabled(bool v) { UiGuard lock(this); enabled_ = v; invalidate(); }
  // False if this control or any ancestor is disabled (a disabled window disables everything in it).
  bool effectively_enabled() const {
    for (const Control* c = this; c; c = c->parent_)
      if (!c->enabled_) return false;
    return true;
  }
  bool hovered() const { return hovered_; }
  bool focused() const { return focused_; }
  virtual bool focusable() const { return false; }
  // The control inside this one that gets the keyboard when this one becomes the place the keyboard is in (a frame that is opened or
  // activated): its content, where that is not the first control in the Tab order. nullptr: the first one.
  virtual Control* initial_focus() { return nullptr; }
  // True while the control draws a text caret (it has the focus and is a place to type): the window then repaints every time the caret
  // changes between shown and hidden (see Window::tick()).
  virtual bool shows_caret() const { return false; }
  // The blink phase to draw a caret with: false in the half of the period where it is hidden. Always true for a control in no window.
  bool caret_visible() const;
  // Asks for a repaint.
  void invalidate() const;

  // --- Painting. paint_tree() paints this control and then its children, clipped to the bounds.
  void paint_tree(Painter& painter);
  virtual void paint(Painter&) {}

  // --- Input. Coordinates are relative to this control.
  virtual void on_mouse_enter() {}
  virtual void on_mouse_leave() {}
  virtual void on_mouse_move(const MouseArgs&) {}
  virtual void on_mouse_down(const MouseArgs&) {}
  virtual void on_mouse_up(const MouseArgs&) {}
  virtual void on_mouse_wheel(const MouseArgs&) {}
  // The wheel was pushed sideways (MouseArgs::wheel_x). For a control that scrolls sideways now (scrolls_sideways()), turning it with Shift held comes here too.
  virtual void on_mouse_wheel_x(const MouseArgs&) {}
  virtual bool scrolls_sideways() const { return false; }
  // True for a control that does nothing with the wheel itself (a label, a meter, a plain panel): the wheel then goes to its parent, so a scrolling container
  // scrolls wherever the pointer is over it.
  virtual bool wheel_to_parent() const { return false; }
  // Return true if the key was used; otherwise it goes to the parent.
  virtual bool on_key(const KeyArgs&) { return false; }
  // A control that takes the keyboard as it is (a remote desktop, a machine's screen): while it has the focus, every key press and release
  // goes to on_raw_key() instead of on_key() - including Tab, Escape and the modifier keys themselves - once the window's key filter has
  // seen the presses (Window::raw_key()). Popups and dragging still take keys first.
  virtual bool wants_raw_keys() const { return false; }
  virtual void on_raw_key(const KeyArgs&, bool /*pressed*/) {}
  virtual void on_focus_changed(bool) {}
  // Called on every ancestor when the mouse goes down on this control or one of its descendants
  // (before the control itself gets the press): a window manager raises the window that was clicked.
  virtual void on_descendant_pressed(Control* /*child_of_this*/) {}
  // Called on the owner of a popup (Window::open_popup) when the popup closes.
  virtual void on_popup_closed(Control*) {}

  // The pointer to draw while the mouse is at (x, y) of this control (or is captured by it).
  virtual CursorShape cursor_shape(int32_t /*x*/, int32_t /*y*/) const { return CursorShape::Arrow; }
  // For CursorShape::Image: the picture (0xAARRGGBB, straight alpha; valid while the UI lock is held) and its hot spot. False: the arrow is drawn.
  virtual bool cursor_image(graphics::Surface* /*image*/, Point* /*hot*/) const { return false; }

  // --- Context menu. A control with one has it opened (at the pointer) by a right-button press on it or on a control inside it that has
  // none of its own, and from the keyboard by the Menu key or Shift+F10 while it or something inside it has the focus. See ContextMenu.
  void set_context_menu(ContextMenu* menu) { UiGuard lock(this); context_menu_ = menu; }
  ContextMenu* context_menu() const { return context_menu_; }
  // Whether a right click at (x, y) of this control opens the menu (a control can keep the right button for itself in places).
  virtual bool accepts_context_menu(int32_t /*x*/, int32_t /*y*/) const { return true; }
  // Called just before the menu opens for a click at (x, y) of this control: a list selects the item under the pointer.
  virtual void prepare_context_menu(int32_t /*x*/, int32_t /*y*/) {}

  // --- Drag and drop (see Window::begin_drag). The window offers a dropped item - `text`, e.g. the path of a file - to the control under the
  // pointer and then to each control around it, until one accepts. (x, y) is the pointer in this control's coordinates, `source` the control
  // the drag started in (it may be this one). on_drop() runs on the handler thread (see Handler), like a fired handler.
  virtual bool accepts_drop(StringView /*text*/, int32_t /*x*/, int32_t /*y*/, const Control* /*source*/) const { return false; }
  virtual void on_drop(StringView /*text*/, int32_t /*x*/, int32_t /*y*/, const Control* /*source*/) {}
  // Called on the control a drag started in when the button was released (dropped: some control took it) or Escape cancelled it (x and y are -1).
  // (x, y) is the pointer in window coordinates. Runs on the input thread under the UI lock.
  virtual void on_drag_ended(bool /*dropped*/, int32_t /*x*/, int32_t /*y*/) {}
  // A control that wants to follow a drag over it (a program's window, which tells its program as the pointer moves) says tracks_drag(); the window then
  // calls on_drag_over() as the pointer moves over it (or anything inside it) with the drag, and on_drag_leave() when the pointer goes elsewhere, the drag
  // is cancelled, or it was dropped on another control. The nearest such control around the one under the pointer is the one told. Input thread, UI lock.
  virtual bool tracks_drag() const { return false; }
  virtual void on_drag_over(StringView /*text*/, int32_t /*x*/, int32_t /*y*/, const Control* /*source*/) {}
  virtual void on_drag_leave() {}

  // --- What the control is, for a program that works the interface in the user's place (see ControlDescription.hpp). With the UI lock held.
  virtual void describe(ControlDescription* out) const { (void)out; }
  // Brings a part (ControlDescription::Part::key) that is not on show into view, as the keyboard would; nothing if that is not possible.
  virtual void reveal_part(uint32_t /*key*/) {}
  // The same for a part of its area where a control inside it is (a scrolling panel); this control's coordinates.
  virtual void reveal_area(const Rect2D& /*area*/) {}
  // A number no other control has had since the system started, by which one that may be gone can be asked for.
  uint32_t serial() const { return serial_; }

  // --- Access keys (see AccessKey.hpp). A control with a text label has one: the frame it is in hands the letters out (Frame::assign_access_keys),
  // the control underlines the letter it was given, and Alt+letter runs access_activate(). Most controls have one label (access_text());
  // a menu bar has one per title and overrides the indexed functions.
  virtual uint32_t access_label_count() const { return access_text().empty() ? 0 : 1; }
  virtual StringView access_label(uint32_t /*label*/) const { return access_text(); }
  // The letter the label asks for (0: whatever the rule gives it).
  virtual char access_key_wanted(uint32_t /*label*/) const { return access_wanted_; }
  // Where in the label the underlined letter is (-1: the label has no access key).
  virtual void set_access_index(uint32_t /*label*/, int32_t index) { access_index_ = static_cast<int16_t>(index); }
  virtual int32_t access_index(uint32_t /*label*/) const { return access_index_; }
  // What Alt+letter does: a button is pressed, a check box toggled, a label moves the focus to the control after it.
  virtual void access_activate(uint32_t /*label*/) {}
  // Asks for a letter of the label instead of the automatic one (0: automatic again).
  void set_access_key(char key) { UiGuard lock(this); access_wanted_ = key; invalidate(); }
  // Alt+`letter` (lower case) was pressed while this control, or one inside it, has the focus: true if it was used (a frame looks for the label).
  virtual bool on_access_key(char /*letter*/) { return false; }
  // F10: opens the first menu of a menu bar. True if this control did.
  virtual bool enter_menu() { return false; }

  // The deepest visible control under (x, y) (this control's coordinates), or nullptr.
  Control* hit_test(int32_t x, int32_t y);
  // True for a control the pointer passes through (a tooltip): hit_test() never returns it, only the controls inside it.
  virtual bool mouse_transparent() const { return false; }
  // True for a control whose handlers (and those of everything inside it) form a lane of their own on the window's
  // handler threads (Window::start_handler_thread): an application window. Handlers of one lane run one at a time,
  // those of different lanes at the same time.
  virtual bool handler_lane() const { return false; }

 protected:
  explicit Control(allocators::IAllocator& allocator) : allocator_(allocator), children_(allocator), serial_(__atomic_add_fetch(&last_serial_, 1, __ATOMIC_RELAXED)) {}
  // Tells the window (if any) that this control is gone, so nothing queued for it runs afterwards.
  ~Control();

  // Runs a handler the way the window wants it run (see Handler): on its handler thread if it has one.
  void fire(const Handler& handler);

  virtual Size default_size() const { return {0, 0}; }
  // The label that carries this control's access key (empty: it has none).
  virtual StringView access_text() const { return StringView(); }
  // Moves `child` to the end of the child list: painted last (on top) and hit first.
  bool move_child_to_front(Control* child);
  // Moves `child` directly above (painted after) or below `anchor`, another child. False if either is not a child.
  bool move_child_next_to(Control* child, Control* anchor, bool above);
  allocators::IAllocator& allocator() const { return allocator_; }

  // Places `child` the way layout() does: no repaint request. (Window::render() lays out every frame; a layout that called set_bounds() would ask for
  // the next frame each time and the window would never rest.)
  static void place(Control& child, const Rect2D& bounds) { child.bounds_ = bounds; }

  Rect2D bounds_;

 private:
  friend class Window;

  allocators::IAllocator& allocator_;
  List<Control*> children_;
  static inline uint32_t last_serial_ = 0;      // (atomic)
  const uint32_t serial_;
  Control* parent_ = nullptr;
  ContextMenu* context_menu_ = nullptr;
  Window* attached_ = nullptr;  // the window whose tree this control is in (also set on a window's popup)
  Window* history_window_ = nullptr;  // the last window it was in: told when the control is destroyed (so the window must outlive its controls)
  void attach(Window* window);   // this control and everything below it
  DockStyle dock_ = DockStyle::None;
  Size size_;
  Insets padding_;
  bool visible_ = true, enabled_ = true, hovered_ = false, focused_ = false;
  char access_wanted_ = 0;
  int16_t access_index_ = -1;
};

}  // namespace gui
