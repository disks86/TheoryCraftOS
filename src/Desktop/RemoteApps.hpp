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

// RemoteApp programs (RDP's MS-RDPERP, Network/RemoteDesktop/Rdp/RdpRail.hpp) as windows of this desktop.
//
// The Remote Desktop window starts the program (RemoteDesktop::connect_program) and keeps the connection's model (rdp::RemoteApps); the desktop
// shows the model's windows through one RemoteAppHost per connection:
//   * RemoteAppSession puts the model behind IWindowsSession, so Win32Windows (the desktop's frames of Windows, X11 and Wayland programs) gives each
//     remote window a frame of its own: the taskbar button with the window's icon and title, Alt+Tab, the stacking, popups (menus, tooltips) and owned
//     windows without a button, and the keyboard and the mouse while one of them is active or under the pointer.
//     The coordinates are the remote desktop's: the session is started at the size of the window manager's area (the desktop's work area is told to
//     the server), so a window's rectangle is where its frame is. The server draws the whole window (its title bar and borders too), so the frames
//     have no caption of their own, and they follow what the server says of the window: its place, size and state come back as windowing orders.
//     What the user does to a frame goes to the server: moving or sizing it (Client Window Move, within the window's Min Max Info), activating it
//     (Activate), the taskbar button's Minimize, Maximize, Restore and Close (System Command). A move or size the server starts (a press on the
//     program's title bar or border: Local Move/Size) is run with the desktop's mouse, as a program's custom title bar is.
//     The picture: with the graphics pipeline, each window's surface (Map Surface To Window); without it, the session's framebuffer within the
//     window's visible region.
//   * RemoteTrayIcons shows the program's notification icons in the taskbar's status area, with their tooltips; a click, Space or Enter, the
//     secondary click, Shift+F10 and the Menu key are told to the program (Notify Event) as Windows would tell it. Their balloons become toasts.
#pragma once
#include <stdint.h>
#include "Desktop/RemoteDesktop.hpp"
#include "Desktop/Win32Windows.hpp"
#include "Desktop/WindowsSession.hpp"
#include "Gui/Control.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace network::remote::rdp {
class RemoteApps;
}
namespace gui {
class ToastCenter;
class WindowManager;
}  // namespace gui

namespace desktop {

class RemoteAppSession final : public IWindowsSession {
 public:
  explicit RemoteAppSession(allocators::IAllocator& allocator) : allocator_(allocator), gone_(allocator), known_(allocator), cursor_pixels_(allocator) {}
  // The model whose windows are shown (null: none; those it had are taken down at the next pump). The model must stay until it is set again.
  void set_model(network::remote::rdp::RemoteApps* model);
  bool has_model() const;
  // Runs `use(model)` with the model held; false when there is none.
  template <typename F>
  bool with_model(F&& use) const {
    kernel::ScopedMutex lock(mutex_);
    if (!model_) return false;
    use(*model_);
    return true;
  }

  // IWindowsSession
  void attach(int32_t, int32_t) override {}
  void set_display(uint32_t width, uint32_t height, ArrayView<const Monitor> monitors) override;
  void take_changes(List<uint32_t>* changed, List<Repaint>* repainted) override;
  uint32_t take_drag(uint32_t* edge) override;
  void windows(List<uint32_t>* out) override;
  bool window_info(uint32_t window, WindowsWindowInfo* out, String* title) override;
  bool draw_window(uint32_t window, graphics::IRenderer2D& renderer, int32_t x, int32_t y, uint32_t* width, uint32_t* height) override;
  void move_window(uint32_t window, const WindowsRect& rect) override;
  void activate_window(uint32_t window) override;
  void window_command(uint32_t window, Command command) override;
  void pointer(Pointer* out) override;
  bool cursor_picture(uint32_t cursor, uint32_t* system_id, List<uint32_t>* argb, uint32_t* width, uint32_t* height, int32_t* hot_x, int32_t* hot_y) override;
  void key(uint8_t hid_usage, bool pressed, uint8_t modifiers) override;
  void mouse_motion(int32_t dx, int32_t dy) override;
  void mouse_position(int32_t x, int32_t y) override;
  void mouse_button(uint32_t button, bool down) override;
  void mouse_wheel(int32_t notches) override;
  void mouse_wheel_x(int32_t notches) override;
  void cursor(int32_t* x, int32_t* y) override;
  bool cursor_confined() override { return false; }
  uint32_t capture_window() override { return 0; }

  // A window's icon as the frames name it: its serial with the top bit set (the pointer pictures have it clear).
  static constexpr uint32_t kIconHandle = 0x80000000u;

 private:
  void send_pointer_locked();
  void send_display_locked();

  allocators::IAllocator& allocator_;
  mutable kernel::Mutex mutex_;
  network::remote::rdp::RemoteApps* model_ = nullptr;
  List<uint32_t> gone_;    // windows shown of a model that went: removed at the next take_changes
  List<uint32_t> known_;   // the windows the frames were told of
  uint32_t last_active_ = 0;
  int32_t x_ = 0, y_ = 0;
  uint8_t buttons_ = 0;
  uint32_t width_ = 0, height_ = 0;
  WindowsRect work_;
  bool have_display_ = false;
  // the session's pointer picture (copied when its serial changes)
  uint64_t cursor_serial_ = ~uint64_t{0};
  bool cursor_hidden_ = false, cursor_custom_ = false;
  List<uint32_t> cursor_pixels_;
  uint32_t cursor_w_ = 0, cursor_h_ = 0, cursor_hot_x_ = 0, cursor_hot_y_ = 0;
};

// The notification icons of one RemoteApp connection, side by side in the taskbar's status area.
class RemoteTrayIcons : public gui::Control {
 public:
  static constexpr int32_t kSlot = 24;   // the width of one icon
  // What a click or a key asks: the icon (its window and id) and what happened, for the owner to tell the program.
  enum class Action : uint8_t { Select, KeySelect, Context, KeyContext };
  using ActionHandler = void (*)(void* context, uint32_t window, uint32_t id, uint32_t version, Action action);

  explicit RemoteTrayIcons(allocators::IAllocator& allocator) : Control(allocator), items_(allocator), hint_(allocator), composed_(allocator) {}
  struct Icon {
    uint32_t window = 0, id = 0, version = 0;
    String tip;
    List<uint32_t> argb;   // 0xAARRGGBB, top row first
    uint32_t width = 0, height = 0;
    explicit Icon(allocators::IAllocator& allocator) : tip(allocator), argb(allocator) {}
  };
  // Replaces the icons (moved out of `icons`, which is left empty). Under the UI lock.
  void set_icons(List<UniquePointer<Icon>>& icons);
  uint32_t count() const { return static_cast<uint32_t>(items_.count()); }
  int32_t wanted_width() const { return static_cast<int32_t>(items_.count()) * kSlot; }
  void on_action(ActionHandler handler, void* context) { action_ = handler, action_context_ = context; }
  // The tooltip: the tip of the icon under the pointer or with the keyboard, and where it is (x in this control).
  StringView hint() const { return hint_.view(); }
  int32_t hint_x() const { return hint_x_; }
  void on_hint_changed(gui::Handler handler) { gui::UiGuard lock(this); hint_changed_ = handler; }
  bool wants_hint() const { return hovered_ >= 0 || focused(); }
  // The icon the keyboard is on (-1: none).
  int32_t selected() const { return selected_; }

  bool focusable() const override { return items_.count() > 0; }
  void paint(gui::Painter& painter) override;
  void on_mouse_down(const gui::MouseArgs& args) override;
  void on_mouse_up(const gui::MouseArgs& args) override;
  void on_mouse_move(const gui::MouseArgs& args) override;
  bool on_key(const gui::KeyArgs& args) override;
  void on_mouse_leave() override;
  void on_focus_changed(bool) override;

 protected:
  gui::Size default_size() const override { return {wanted_width(), 0}; }

 private:
  int32_t at(int32_t x) const;
  void act(int32_t index, Action action);
  void update_hint();

  List<UniquePointer<Icon>> items_;
  String hint_;
  int32_t hint_x_ = 0, hovered_ = -1, selected_ = 0, pressed_ = -1;
  gui::MouseButton pressed_button_ = gui::MouseButton::Left;
  ActionHandler action_ = nullptr;
  void* action_context_ = nullptr;
  gui::Handler hint_changed_;
  List<uint32_t> composed_;   // (paint's scratch: an icon over the face colour)
};

// One RemoteApp connection on the desktop: its frames and its tray icons.
class RemoteAppHost {
 public:
  explicit RemoteAppHost(allocators::IAllocator& allocator);
  RemoteAppHost(const RemoteAppHost&) = delete;
  RemoteAppHost& operator=(const RemoteAppHost&) = delete;

  // Shows the model's windows (false if another model is shown here); takes them down again (`model` must be the one shown).
  bool attach(network::remote::rdp::RemoteApps* model);
  void detach(network::remote::rdp::RemoteApps* model);
  bool shows(const network::remote::rdp::RemoteApps* model) const;
  bool in_use() const { return session_.has_model(); }

  RemoteAppSession& session() { return session_; }
  Win32Windows& windows() { return windows_; }
  RemoteTrayIcons& tray() { return tray_; }
  // The desktop's pump (not under the UI lock): the frames follow the windows, the tray its icons, balloons become toasts. True when the tray's
  // width changed (the taskbar is laid out again).
  bool pump(gui::WindowManager& manager, gui::ToastCenter* toasts);

 private:
  static void on_tray_action(void* self, uint32_t window, uint32_t id, uint32_t version, RemoteTrayIcons::Action action);
  static void on_balloon_click(void* self, gui::Control&);

  allocators::IAllocator& allocator_;
  RemoteAppSession session_;
  Win32Windows windows_;
  RemoteTrayIcons tray_;
  uint64_t tray_serial_ = ~uint64_t{0};
  uint32_t balloon_window_ = 0, balloon_id_ = 0;
  bool session_set_ = false;
};

// The desktop's RemoteApp connections (IRemoteAppDesktop for its Remote Desktop windows): up to kMaxConnections at once, each a RemoteAppHost made
// once and kept for the desktop's life (the input taps reach them from the input pump's thread without a lock on their list).
class RemoteAppDesktop final : public IRemoteAppDesktop {
 public:
  static constexpr uint32_t kMaxConnections = 4;
  explicit RemoteAppDesktop(allocators::IAllocator& allocator);
  RemoteAppDesktop(const RemoteAppDesktop&) = delete;
  RemoteAppDesktop& operator=(const RemoteAppDesktop&) = delete;

  // Where the windows go and the balloons are shown. Before the first pump.
  void set_manager(gui::WindowManager* manager, gui::ToastCenter* toasts) { manager_ = manager, toasts_ = toasts; }
  // The tray icons go in `tray` (docked left, hidden while a connection has none); `hint` runs when one's tooltip changes (the sender is its
  // RemoteTrayIcons). remove_from_tray() takes them out again (before the panel goes).
  void add_to_tray(gui::Panel& tray, gui::Handler hint);
  void remove_from_tray(gui::Panel& tray);
  // The width the icons take in the tray.
  int32_t tray_width() const;
  // The desktop's pump (not under the UI lock). True when the tray's width changed.
  bool pump();
  // The input taps (the input pump's thread), and the monitors (as Win32Windows::set_monitors).
  void tap_key(const hardware::KeyEvent& event, uint8_t modifiers);
  void tap_mouse(const hardware::MouseEvent& event, int32_t* x, int32_t* y);
  void set_monitors(ArrayView<const gui::Rect2D> regions, ArrayView<const gui::Rect2D> areas);
  RemoteAppHost* host(uint32_t index) { return index < kMaxConnections ? hosts_[index].get() : nullptr; }

  // IRemoteAppDesktop (the interface's thread).
  bool show_remote_apps(network::remote::rdp::RemoteApps& apps) override;
  void hide_remote_apps(network::remote::rdp::RemoteApps& apps) override;
  void remote_apps_area(uint32_t* width, uint32_t* height) override;

 private:
  UniquePointer<RemoteAppHost> hosts_[kMaxConnections];
  gui::WindowManager* manager_ = nullptr;
  gui::ToastCenter* toasts_ = nullptr;
};

}  // namespace desktop
