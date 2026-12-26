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

// A top-level window: a bevelled frame with a title bar, minimize / maximize / close buttons in its top
// right corner, and a client area for ordinary controls (add them to the frame; they are laid out
// by dock style inside client_rect()). Frames live in a WindowManager, which stacks them, makes
// one active and does what the buttons ask. Each button can be disabled: it is then drawn greyed and
// ignores clicks (a dialog disables minimize and maximize).
//
// A frame can also be a tab of a TabFrame (a window that holds several frames, one shown at a time): it then has no title bar, border or
// buttons of its own, only its client area, which fills the tab area of the host. Everything that works on the window - minimize, maximize,
// dock, activate, state(), active(), manager() - then means the host window (close() closes just the tab); host() tells which one.
// The same goes for a frame that is a part of another one (embed(): the page view of a reader, which is a window of its own elsewhere): it is a control of the
// frame that holds it, placed by its dock style like any other, and holder() says which one that is. A part cannot be closed or made fullscreen.
// The title bar drags the window, and a double click on it maximizes the window or restores it (as Windows does); the borders resize it (unless set_resizable(false)). Four more buttons left of those dock the window to a
// half of the desktop area - the left or right half, or the upper or lower one - and pressing the one of the edge the window is docked at
// puts it back. A sixth button tiles all the windows (up to four, the topmost ones) into a grid, a quarter of the area each. Every application window has them,
// whatever program or windowing system made it (a native program, a Windows program, an X or Wayland client), when its title bar is wide enough for them; a
// dialog does not (a modal window, or one that is not in the taskbar: a Windows program's owned window). A window that cannot be resized keeps its size: docked
// or tiled, it is placed in the middle of its half or cell (at the cell's top left corner when it is larger). Moving or resizing a docked window frees it;
// maximizing it and restoring that brings back the size it had before it was docked.
// The window menu (Restore, Minimize, Maximize, Close, as the taskbar button's menu has them) opens on a right click on the title bar, on Alt+Space, and when a
// program of another windowing system asks for it (show_window_menu: a Wayland client's xdg_toplevel.show_window_menu, which draws its own title bar).
#pragma once
#include "Gui/Control.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace gui {

class WindowManager;
class TabFrame;
class ContextMenu;
class MenuItem;

class Frame : public Control {
 public:
  static constexpr int32_t kBorder = 6, kTitleHeight = 18, kButtonWidth = 16, kButtonHeight = 14;
  static constexpr int32_t kMinWidth = 140, kMinHeight = 60;

  enum class State : uint8_t { Normal, Minimized, Maximized };
  enum class Dock : uint8_t { None, Left, Right, Top, Bottom, Tile };
  enum class Part : uint8_t { None, Minimize, Maximize, Close, TitleBar, Client, Left, Right, Top, Bottom, TopLeft, TopRight, BottomLeft, BottomRight,
                              DockLeft, DockRight, DockTop, DockBottom, Tile };

  explicit Frame(allocators::IAllocator& allocator) : Control(allocator), title_(allocator), icon_(allocator), parts_(allocator) {}
  ~Frame();

  void set_title(StringView title) {
    UiGuard lock(this);
    title_.assign(title);
    invalidate();
    if (host_) host_changed_title();
  }
  StringView title() const { return title_.view(); }

  // A small picture left of the title (and on the taskbar button): 0xAARRGGBB pixels, straight alpha, top row first; scaled to kIconSize. Empty: none.
  static constexpr uint32_t kIconSize = 16;
  void set_icon(ArrayView<const uint32_t> argb, uint32_t width, uint32_t height);
  bool has_icon() const { return icon_.count() == kIconSize * kIconSize; }
  // The icon to draw (valid while the UI lock is held and the icon is not changed); false if there is none.
  bool icon(graphics::Surface* out) const;

  // The three title bar buttons (all enabled by default), and whether the borders resize.
  void set_minimize_enabled(bool enabled) { UiGuard lock(this); can_minimize_ = enabled; invalidate(); }
  void set_maximize_enabled(bool enabled) { UiGuard lock(this); can_maximize_ = enabled; invalidate(); }
  void set_close_enabled(bool enabled) { UiGuard lock(this); can_close_ = enabled; invalidate(); }
  bool minimize_enabled() const { return can_minimize_; }
  bool maximize_enabled() const { return can_maximize_; }
  bool close_enabled() const { return can_close_; }
  void set_resizable(bool resizable) { UiGuard lock(this); resizable_ = resizable; }
  // Escape closes the window (dialogs).
  void set_escape_closes(bool closes) { UiGuard lock(this); escape_closes_ = closes; }
  // Undecorated: no title bar, border or buttons, only the client area (a window whose program draws all of itself, such as a Windows program's popup).
  void set_decorated(bool decorated) { UiGuard lock(this); decorated_ = decorated; invalidate(); }
  bool decorated() const { return decorated_; }
  // Not activatable: the manager raises the window but never makes it the active one (a menu or tooltip of a Windows program keeps its owner active).
  void set_activatable(bool activatable) { UiGuard lock(this); activatable_ = activatable; }
  bool activatable() const { return activatable_; }
  // The client area is wholly painted by its controls (a picture that covers it): the frame does not fill it first.
  void set_opaque_client(bool opaque) { UiGuard lock(this); opaque_client_ = opaque; invalidate(); }
  // The band of the stack the window lives in: the manager keeps every window of a lower layer below every window of a higher one, whatever is raised.
  // Normal is the desktop's and the programs' windows; the others are panels, backgrounds, docks and overlays (a Wayland layer surface, a Windows program's
  // topmost window). A window of another layer is placed where its program says: the manager does not keep it inside an area, maximize, dock, tile or cycle it.
  enum class Layer : int8_t { Background = -2, Bottom = -1, Normal = 0, Top = 1, Overlay = 2 };
  void set_layer(Layer layer);
  Layer layer() const { return layer_; }
  // Space the window keeps for itself along an edge of the area it is on (a panel's exclusive zone): the manager's areas leave out `size` pixels from that
  // edge while the window is shown, so maximized windows and new ones stay clear of it. Edge None (or size 0): nothing kept.
  enum class Edge : uint8_t { None, Left, Top, Right, Bottom };
  void set_reserve(Edge edge, uint32_t size);
  Edge reserve_edge() const { return reserve_edge_; }
  uint32_t reserve_size() const { return reserve_size_; }
  // Whether the taskbar (and Alt+Tab) list the window.
  void set_in_taskbar(bool in_taskbar) { UiGuard lock(this); in_taskbar_ = in_taskbar; }
  bool in_taskbar() const { return in_taskbar_ && !modal_; }
  // Fired (see Handler: on the window's handler thread, if it has one) after the window was closed and
  // removed from its manager.
  void on_closed(Handler handler) { UiGuard lock(this); closed_ = handler; }

  State state() const;
  // Where the window goes back to: its bounds, or - maximized, docked or tiled (or minimized from one of those) - the ones from before.
  Rect2D normal_bounds() const;
  // The state a minimized window comes back to (Normal or Maximized).
  State state_before_minimize() const;
  // The half of the desktop the window is docked to (None: free).
  Dock docked() const { return docked_; }
  // Whether the window can be docked and tiled: an application window (decorated, not modal, in the taskbar, in the Normal layer), resizable or not.
  bool dock_enabled() const { return decorated_ && !modal_ && in_taskbar_ && layer_ == Layer::Normal; }
  bool resizable() const { return resizable_; }
  // Where the window goes when it is docked or tiled into `cell`: the cell, or - for a window that cannot be resized - its own size in the middle of it.
  Rect2D fit_into(const Rect2D& cell) const;
  bool active() const;
  // The tabbed window this frame is a tab of (nullptr: it is a window of its own).
  Frame* host() const;
  bool embedded() const { return outer() != nullptr; }
  // Takes a frame that is in no window in as a control of this one (see above), or of `place`, a control inside of it. The caller keeps it alive until this frame
  // is gone or release() was called.
  bool embed(Frame* part, Control* place = nullptr);
  bool release(Frame* part);
  Frame* holder() const { return holder_; }
  // This frame as a tabbed window (nullptr: it is not one).
  virtual TabFrame* as_tabs() { return nullptr; }
  // A number the program that made the frame can give it to tell the kinds of windows apart (a new tab opens a window of the same kind).
  void set_app_kind(uint8_t kind) { app_kind_ = kind; }
  uint8_t app_kind() const { return app_kind_; }
  // The size the frame had as a window of its own (before it became a tab); empty if it has not been a tab yet.
  Rect2D home_bounds() const { return home_; }
  bool modal() const { return modal_; }
  WindowManager* manager() const { return __atomic_load_n(&manager_, __ATOMIC_ACQUIRE); }  // safe from any thread
  // What the manager does for the buttons; no-ops while the frame is not in a manager.
  void minimize();
  void maximize();   // or restore, if already maximized
  void restore();
  void close();
  // Fullscreen: the frame fills the window manager's area with no title bar, border or tab strip (a tab does this for the window that holds it); the state it
  // had comes back when it is switched off.
  void set_fullscreen(bool on);
  bool fullscreen() const;
  void activate();
  // Docks the window to `edge`, or puts it back where it was when it is docked there already (Dock::None also frees it).
  void dock(Dock edge);
  // The tile button: the windows are arranged in a grid (see WindowManager::tile()); pressed again by a tiled window, they all go back.
  void tile();

  // Opens the window menu at (x, y), frame coordinates (from_keyboard: its first item highlighted). False when it cannot (the frame is in no window, is a
  // tab, or a menu is open already). The menu is made the first time.
  bool show_window_menu(int32_t x, int32_t y, bool from_keyboard = false);
  ContextMenu* window_menu() const { return window_menu_.get(); }      // (tests: null until it was first opened)

  // Where a point (frame coordinates) lies: a button, the title bar, a border, the client area.
  Part part_at(int32_t x, int32_t y) const;
  Rect2D button_rect(Part button) const;

  // A double arrow over the borders and corners that resize the window (and while one is being dragged).
  CursorShape cursor_shape(int32_t x, int32_t y) const override;
  Rect2D client_rect() const override;
  bool handler_lane() const override { return true; }
  void paint(Painter& painter) override;
  void on_mouse_down(const MouseArgs& args) override;
  void on_mouse_move(const MouseArgs& args) override;
  void on_mouse_up(const MouseArgs& args) override;
  bool on_key(const KeyArgs& args) override;

  // Access keys (see AccessKey.hpp). The frame is the scope: every label in it (menu titles, buttons, check boxes, labels ending in a colon) gets a letter
  // that no other label in the frame has, in the order the controls were added. Done before the frame is painted and before a key is looked up, so the
  // underlines always match. A tab leaves it to the window that holds it.
  void assign_access_keys();
  // Alt+letter: activates the control whose label has that access key. False if no enabled, visible control has it.
  bool on_access_key(char letter) override;
  void describe(ControlDescription* out) const override;

 protected:
  // Told when the manager the frame is in changes (a window manager added or removed it): a tabbed window passes that on to its tabs.
  virtual void manager_changed() {}
  // Asked before close() closes the window: false keeps it open (a Windows program's window asks the program, which destroys it if it agrees).
  virtual bool close_requested() { return true; }
  // Told when the window manager closes the frame (after it was taken out), or its tabbed window closes it as a tab: a tabbed window closes its tabs,
  // a program lets go of what it was doing (a page stops its sounds and scripts).
  virtual void window_closed(Window* /*window*/) {}
  // A tab changed its title / the host is asked to...
  virtual void tab_title_changed(Frame* /*tab*/) {}

  // The tab-side hooks of TabFrame; the closed handler of a frame is run the way the window manager runs it.
  void run_closed_handler(Window* window);

  // The frame this one is inside of, as a tab or as a part; null: it is a window of its own.
  Frame* outer() const;

 private:
  friend class WindowManager;
  friend class TabFrame;
  void host_changed_title();
  // The frame, with its parts, is in another manager (or in none) from now on.
  void set_manager(WindowManager* manager);
  static void menu_opening(void* self, Control&);
  static void menu_restore(void* self, Control&);
  static void menu_minimize(void* self, Control&);
  static void menu_maximize(void* self, Control&);
  static void menu_close(void* self, Control&);

  bool button_enabled(Part button) const;
  // The dock and tile buttons are drawn: the window can be docked and its title bar is wide enough for them.
  bool dock_buttons_shown() const;
  void draw_button(Painter& painter, Part button);
  static bool is_dock_part(Part part) { return part >= Part::DockLeft && part <= Part::DockBottom; }
  static Dock dock_of(Part part) { return static_cast<Dock>(static_cast<uint8_t>(part) - static_cast<uint8_t>(Part::DockLeft) + 1); }

  String title_;
  mutable List<uint32_t> icon_;      // kIconSize x kIconSize, or empty (mutable: handed to the renderer as a Surface, which only reads it)
  Handler closed_;
  WindowManager* manager_ = nullptr;
  State state_ = State::Normal;
  State before_minimize_ = State::Normal;
  Rect2D restore_bounds_;
  bool can_minimize_ = true, can_maximize_ = true, can_close_ = true, resizable_ = true;
  bool escape_closes_ = false;
  bool decorated_ = true, activatable_ = true, in_taskbar_ = true, opaque_client_ = false;
  Layer layer_ = Layer::Normal;
  Edge reserve_edge_ = Edge::None;
  uint32_t reserve_size_ = 0;
  Dock docked_ = Dock::None;
  uint8_t tile_slot_ = 0, tile_count_ = 0;   // the place in the grid while docked_ is Tile
  TabFrame* host_ = nullptr;
  Frame* holder_ = nullptr;
  List<Frame*> parts_;      // the frames that are parts of this one
  bool fullscreen_ = false, fullscreen_maximized_ = false;
  uint8_t app_kind_ = 0;
  Rect2D home_;
  bool active_ = false, modal_ = false;
  // Mouse interaction in progress.
  Part pressed_ = Part::None;  // a title bar button held down
  bool pressed_inside_ = false;
  Part dragging_ = Part::None;  // TitleBar (moving) or a border (resizing)
  int32_t grab_x_ = 0, grab_y_ = 0;
  Rect2D grab_bounds_;
  // The last left press on the title bar (a second one close in time and place maximizes or restores the window, as Windows does).
  bool title_click_valid_ = false;
  uint64_t last_title_click_us_ = 0;
  int32_t last_title_click_x_ = 0, last_title_click_y_ = 0;
  // The window menu (made when first opened).
  UniquePointer<ContextMenu> window_menu_;
  MenuItem *restore_item_ = nullptr, *minimize_item_ = nullptr, *maximize_item_ = nullptr, *close_item_ = nullptr;
};

}  // namespace gui
