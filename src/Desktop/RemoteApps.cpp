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

#include "Desktop/RemoteApps.hpp"
#include "Gui/Controls/ToastCenter.hpp"
#include "Gui/Painter.hpp"
#include "Gui/Theme.hpp"
#include "Gui/Windows/WindowManager.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Network/RemoteDesktop/Rdp/RdpRail.hpp"
#include "Network/RemoteDesktop/RemoteSession.hpp"
#include "Utility/Move.hpp"

namespace desktop {

using network::remote::RemoteCursor;
using network::remote::RemoteFramebuffer;
using network::remote::RemoteSession;
using network::remote::rdp::RemoteApps;
using network::remote::rdp::RemoteWindowInfo;
namespace rail = network::remote::rdp::rail;

namespace {

rail::Rect to_rail(const WindowsRect& r) {
  return rail::Rect{r.x, r.y, r.x + static_cast<int32_t>(r.width), r.y + static_cast<int32_t>(r.height)};
}

}  // namespace

// --- the windows -------------------------------------------------------------------------------------------------------------------------------

void RemoteAppSession::set_model(RemoteApps* model) {
  kernel::ScopedMutex lock(mutex_);
  if (model == model_) return;
  // The frames of the windows shown so far go at the next pump.
  for (uint32_t w : known_) (void)gone_.push_back(w);
  known_.clear();
  model_ = model;
  last_active_ = 0;
  buttons_ = 0;
  cursor_serial_ = ~uint64_t{0};
  if (model_ && have_display_) send_display_locked();
}

bool RemoteAppSession::has_model() const {
  kernel::ScopedMutex lock(mutex_);
  return model_ != nullptr;
}

void RemoteAppSession::send_display_locked() {
  // The remote desktop is the window manager's area: its work area leaves out the taskbar, which is along the bottom or the top.
  const rail::Rect display{0, 0, static_cast<int32_t>(width_), static_cast<int32_t>(height_)};
  const rail::Rect work = to_rail(work_);
  rail::Rect taskbar{0, work.bottom, display.right, display.bottom};
  if (work.bottom >= display.bottom && work.top > 0) taskbar = rail::Rect{0, 0, display.right, work.top};
  (void)model_->display_changed(display, work, taskbar);   // (memory short: the server keeps what it had)
  // The server's desktop follows, if the session can be resized (display control).
  bool resize = false;
  (void)model_->with_framebuffer([&](RemoteFramebuffer& fb) {
    kernel::ScopedMutex fb_lock(fb.mutex());
    resize = fb.width() != width_ || fb.height() != height_;
  });
  if (resize) (void)model_->request_size(width_, height_);
}

void RemoteAppSession::set_display(uint32_t width, uint32_t height, ArrayView<const Monitor> monitors) {
  kernel::ScopedMutex lock(mutex_);
  width_ = width, height_ = height;
  work_ = monitors.size() > 0 ? monitors[0].work : WindowsRect{0, 0, width, height};
  if (work_.width == 0 || work_.height == 0) work_ = WindowsRect{0, 0, width, height};
  have_display_ = true;
  if (model_) send_display_locked();
}

void RemoteAppSession::take_changes(List<uint32_t>* changed, List<Repaint>* repainted) {
  kernel::ScopedMutex lock(mutex_);
  changed->clear();
  repainted->clear();
  for (uint32_t w : gone_) (void)changed->push_back(w);
  gone_.clear();
  if (!model_) return;
  List<uint32_t> ids(allocator_);
  List<RemoteApps::Repaint> parts(allocator_);
  model_->take_changes(&ids, &parts);
  for (uint32_t w : ids) {
    (void)changed->push_back(w);
    bool listed = false;
    for (uint32_t k : known_) listed |= k == w;
    if (!listed) (void)known_.push_back(w);   // (a frame may be made for it)
  }
  for (const RemoteApps::Repaint& r : parts) {
    const rail::Rect& d = r.dirty;
    (void)repainted->push_back(Repaint{r.window, WindowsRect{d.left, d.top, static_cast<uint32_t>(d.right - d.left), static_cast<uint32_t>(d.bottom - d.top)}});
  }
}

uint32_t RemoteAppSession::take_drag(uint32_t* edge) {
  kernel::ScopedMutex lock(mutex_);
  *edge = 0;
  return model_ ? model_->take_move_size(edge) : 0;
}

void RemoteAppSession::windows(List<uint32_t>* out) {
  kernel::ScopedMutex lock(mutex_);
  out->clear();
  if (!model_) return;
  model_->windows(out);
  for (uint32_t w : *out) {
    bool listed = false;
    for (uint32_t k : known_) listed |= k == w;
    if (!listed) (void)known_.push_back(w);
  }
}

bool RemoteAppSession::window_info(uint32_t window, WindowsWindowInfo* out, String* title) {
  kernel::ScopedMutex lock(mutex_);
  *out = WindowsWindowInfo();
  RemoteWindowInfo r;
  if (!model_ || !model_->window(window, &r, title)) {
    for (uint64_t i = 0; i < known_.count(); ++i)
      if (known_[i] == window) (void)known_.remove_at(i--);
    return false;
  }
  const uint32_t style = r.style, ex = r.ex_style;
  out->exists = true;
  out->visible = r.show_state != rail::kShowHide && !r.cloaked && r.width > 0 && r.height > 0;
  out->minimized = r.show_state == rail::kShowMinimized;
  // (the server's own rectangle is followed even when it maximizes the window, borders off the screen and all: not the desktop's maximized place)
  out->maximized = false;
  out->active = r.active;
  out->caption = false;   // the server draws the title bar and the borders
  out->sizable = (style & rail::kWsThickFrame) != 0;
  out->minimize_box = (style & rail::kWsMinimizeBox) != 0;
  out->maximize_box = (style & rail::kWsMaximizeBox) != 0;
  out->tool = (ex & rail::kWsExToolWindow) != 0 || r.taskbar_button != 0;   // (TaskbarButton 1: the server wants none)
  out->topmost = (ex & rail::kWsExTopmost) != 0;
  const bool app_window = (ex & rail::kWsExAppWindow) != 0;
  out->owned = r.owner != 0 && !app_window;
  // Menus, tooltips, drop-downs: popups without a title bar that do not take the activation, or belong to another window.
  out->popup = (style & rail::kWsPopup) != 0 && (style & rail::kWsCaption) != rail::kWsCaption && !app_window &&
               ((ex & (rail::kWsExToolWindow | rail::kWsExNoActivate)) != 0 || r.owner != 0);
  out->icon = r.icon_serial ? kIconHandle | static_cast<uint32_t>(r.icon_serial & 0x7FFFFFFFu) : 0;
  out->window = WindowsRect{r.x, r.y, r.width, r.height};
  out->surface = out->window;
  return true;
}

bool RemoteAppSession::draw_window(uint32_t window, graphics::IRenderer2D& renderer, int32_t x, int32_t y, uint32_t* width, uint32_t* height) {
  kernel::ScopedMutex lock(mutex_);
  RemoteWindowInfo r;
  if (!model_ || !model_->window(window, &r, nullptr)) return false;
  *width = r.width, *height = r.height;
  if (r.graphics) {   // the window's own surface (the graphics pipeline), scaled to the window if the server asked for that
    bool drawn = false;
    (void)model_->with_graphics(window, [&](ArrayView<uint32_t> pixels, uint32_t pw, uint32_t ph, uint32_t tw, uint32_t th) {
      graphics::Surface s;
      s.pixels = pixels, s.width = pw, s.height = ph, s.pitch = pw;
      if (tw == pw && th == ph) renderer.draw_image(s, graphics::Rect2D{0, 0, pw, ph}, x, y);
      else
        renderer.draw_image_scaled(s, graphics::RectF{0, 0, static_cast<float>(pw), static_cast<float>(ph)}, graphics::Rect2D{x, y, tw, th},
                                   graphics::ImageFilter::Bilinear);
      drawn = true;
    });
    if (drawn) return true;
  }
  // The framebuffer within the window's visible region (copied out first: the model's lock is never held with the framebuffer's).
  List<rail::Rect> parts(allocator_);
  if (!model_->visible_parts(window, &parts)) return false;
  const rail::Rect box{r.x, r.y, r.x + static_cast<int32_t>(r.width), r.y + static_cast<int32_t>(r.height)};
  return model_->with_framebuffer([&](RemoteFramebuffer& fb) {
    kernel::ScopedMutex fb_lock(fb.mutex());
    const graphics::Surface s = fb.surface();
    const int32_t fw = static_cast<int32_t>(fb.width()), fh = static_cast<int32_t>(fb.height());
    for (const rail::Rect& p : parts) {
      const int32_t left = p.left > box.left ? p.left : box.left, top = p.top > box.top ? p.top : box.top;
      int32_t right = p.right < box.right ? p.right : box.right, bottom = p.bottom < box.bottom ? p.bottom : box.bottom;
      const int32_t l = left < 0 ? 0 : left, t = top < 0 ? 0 : top;
      right = right > fw ? fw : right;
      bottom = bottom > fh ? fh : bottom;
      if (right <= l || bottom <= t) continue;
      renderer.draw_image(s, graphics::Rect2D{l, t, static_cast<uint32_t>(right - l), static_cast<uint32_t>(bottom - t)}, x + (l - r.x), y + (t - r.y));
    }
  });
}

void RemoteAppSession::move_window(uint32_t window, const WindowsRect& rect) {
  kernel::ScopedMutex lock(mutex_);
  RemoteWindowInfo r;
  if (!model_ || !model_->window(window, &r, nullptr)) return;
  if (r.x == rect.x && r.y == rect.y && r.width == rect.width && r.height == rect.height) return;   // (where the server has it already)
  (void)model_->move_window(window, to_rail(rect));
}

void RemoteAppSession::activate_window(uint32_t window) {
  kernel::ScopedMutex lock(mutex_);
  if (!model_) return;
  if (window == 0) {   // a desktop window took the activation: the program's last active one is told it lost it
    if (last_active_) (void)model_->activate(last_active_, false);
    last_active_ = 0;
    return;
  }
  last_active_ = window;
  if (model_->active_window() != window) (void)model_->activate(window, true);
}

void RemoteAppSession::window_command(uint32_t window, Command command) {
  kernel::ScopedMutex lock(mutex_);
  if (!model_) return;
  static constexpr uint16_t kCommands[] = {rail::kScClose, rail::kScMinimize, rail::kScMaximize, rail::kScRestore};
  (void)model_->system_command(window, kCommands[static_cast<uint32_t>(command) & 3]);
}

void RemoteAppSession::pointer(Pointer* out) {
  kernel::ScopedMutex lock(mutex_);
  *out = Pointer();
  if (!model_) return;
  (void)model_->with_session([&](RemoteSession& session) {
    const uint64_t serial = session.cursor_serial();
    if (serial == cursor_serial_) return;
    cursor_serial_ = serial;
    RemoteCursor c(allocator_);
    cursor_custom_ = session.copy_cursor(&c) && !c.hidden && c.width != 0 && c.pixels.count() >= uint64_t{c.width} * c.height;
    cursor_hidden_ = c.hidden;
    if (cursor_custom_ && cursor_pixels_.resize(c.pixels.count())) {
      cursor_pixels_.view().copy_from(c.pixels.view());
      cursor_w_ = c.width, cursor_h_ = c.height, cursor_hot_x_ = c.hot_x, cursor_hot_y_ = c.hot_y;
    } else {
      cursor_custom_ = false;
    }
  });
  out->hidden = cursor_hidden_;
  out->cursor = cursor_custom_ ? static_cast<uint32_t>(1 + (cursor_serial_ & 0x7FFFFFFEu)) : 0;
}

bool RemoteAppSession::cursor_picture(uint32_t cursor, uint32_t* system_id, List<uint32_t>* argb, uint32_t* width, uint32_t* height, int32_t* hot_x,
                                      int32_t* hot_y) {
  kernel::ScopedMutex lock(mutex_);
  *system_id = 0;
  *hot_x = *hot_y = 0;
  argb->clear();
  if (!model_) return false;
  if (cursor & kIconHandle) {   // a window's icon: the window whose icon has that serial
    List<uint32_t> ids(allocator_);
    model_->windows(&ids);
    for (uint32_t id : ids) {
      RemoteWindowInfo r;
      if (!model_->window(id, &r, nullptr) || (kIconHandle | static_cast<uint32_t>(r.icon_serial & 0x7FFFFFFFu)) != cursor) continue;
      return model_->icon(id, false, argb, width, height);
    }
    return false;
  }
  if (!cursor_custom_ || !argb->resize(cursor_pixels_.count())) return false;
  argb->view().copy_from(cursor_pixels_.view());
  *width = cursor_w_, *height = cursor_h_;
  *hot_x = static_cast<int32_t>(cursor_hot_x_), *hot_y = static_cast<int32_t>(cursor_hot_y_);
  return true;
}

void RemoteAppSession::key(uint8_t hid_usage, bool pressed, uint8_t modifiers) {
  kernel::ScopedMutex lock(mutex_);
  if (model_) model_->key(hid_usage, pressed, modifiers);
}

void RemoteAppSession::send_pointer_locked() {
  if (model_) model_->pointer(x_, y_, buttons_);
}

void RemoteAppSession::mouse_motion(int32_t dx, int32_t dy) {
  kernel::ScopedMutex lock(mutex_);
  const int32_t right = width_ ? static_cast<int32_t>(width_) - 1 : 0x7FFF, bottom = height_ ? static_cast<int32_t>(height_) - 1 : 0x7FFF;
  const int32_t x = x_ + dx, y = y_ + dy;
  x_ = x < 0 ? 0 : x > right ? right : x;
  y_ = y < 0 ? 0 : y > bottom ? bottom : y;
  send_pointer_locked();
}

void RemoteAppSession::mouse_position(int32_t x, int32_t y) {
  kernel::ScopedMutex lock(mutex_);
  x_ = x, y_ = y;
  send_pointer_locked();
}

void RemoteAppSession::mouse_button(uint32_t button, bool down) {
  kernel::ScopedMutex lock(mutex_);
  static constexpr uint8_t kBits[] = {0, network::remote::button::kLeft, network::remote::button::kRight, network::remote::button::kMiddle};
  if (button == 0 || button > 3) return;
  const uint8_t bit = kBits[button];
  buttons_ = static_cast<uint8_t>(down ? buttons_ | bit : buttons_ & ~bit);
  send_pointer_locked();
}

void RemoteAppSession::mouse_wheel(int32_t notches) {
  kernel::ScopedMutex lock(mutex_);
  if (model_) model_->wheel(x_, y_, buttons_, notches, 0);
}

void RemoteAppSession::mouse_wheel_x(int32_t notches) {
  kernel::ScopedMutex lock(mutex_);
  if (model_) model_->wheel(x_, y_, buttons_, 0, notches);
}

void RemoteAppSession::cursor(int32_t* x, int32_t* y) {
  kernel::ScopedMutex lock(mutex_);
  *x = x_, *y = y_;
}

// --- the tray icons ------------------------------------------------------------------------------------------------------------------------------

void RemoteTrayIcons::set_icons(List<UniquePointer<Icon>>& icons) {
  items_.clear();
  for (UniquePointer<Icon>& icon : icons)
    if (!items_.push_back(util::move(icon))) [[unlikely]] break;   // (memory short: the icons that fit)
  icons.clear();
  if (selected_ >= static_cast<int32_t>(items_.count())) selected_ = items_.count() ? static_cast<int32_t>(items_.count()) - 1 : 0;
  if (hovered_ >= static_cast<int32_t>(items_.count())) hovered_ = -1;
  if (pressed_ >= static_cast<int32_t>(items_.count())) pressed_ = -1;
  update_hint();
  invalidate();
}

int32_t RemoteTrayIcons::at(int32_t x) const {
  if (x < 0) return -1;
  const int32_t i = x / kSlot;
  return i < static_cast<int32_t>(items_.count()) ? i : -1;
}

void RemoteTrayIcons::act(int32_t index, Action action) {
  if (index < 0 || index >= static_cast<int32_t>(items_.count()) || !action_) return;
  const Icon& icon = *items_[static_cast<uint64_t>(index)];
  action_(action_context_, icon.window, icon.id, icon.version, action);
}

void RemoteTrayIcons::update_hint() {
  const int32_t i = hovered_ >= 0 ? hovered_ : focused() ? selected_ : -1;
  hint_.clear();
  if (i >= 0 && i < static_cast<int32_t>(items_.count())) (void)hint_.assign(items_[static_cast<uint64_t>(i)]->tip.view());
  hint_x_ = (i < 0 ? 0 : i) * kSlot;
  fire(hint_changed_);
}

// Each icon at 16 x 16 in its slot (nearest neighbour from its own size), over the face colour; the one the keyboard is on has the focus frame.
void RemoteTrayIcons::paint(gui::Painter& painter) {
  const gui::Theme& t = painter.theme();
  painter.fill({0, 0, bounds_.width, bounds_.height}, t.face);
  constexpr uint32_t kSide = 16;
  if (!composed_.resize(kSide * kSide)) return;
  const int32_t top = (static_cast<int32_t>(bounds_.height) - static_cast<int32_t>(kSide)) / 2;
  for (uint64_t i = 0; i < items_.count(); ++i) {
    const Icon& icon = *items_[i];
    const int32_t left = static_cast<int32_t>(i) * kSlot;
    const bool down = pressed_ == static_cast<int32_t>(i);
    if (down) painter.bevel({left, 0, kSlot, bounds_.height}, true);
    if (icon.width && icon.height && icon.argb.count() >= uint64_t{icon.width} * icon.height) {
      const uint32_t back = t.face;
      for (uint32_t y = 0; y < kSide; ++y)
        for (uint32_t x = 0; x < kSide; ++x) {
          const uint32_t p = icon.argb[uint64_t{y * icon.height / kSide} * icon.width + x * icon.width / kSide];
          const uint32_t a = p >> 24, na = 255 - a;
          auto mix = [&](uint32_t shift) { return (((p >> shift) & 0xFF) * a + ((back >> shift) & 0xFF) * na + 127) / 255 << shift; };
          composed_[uint64_t{y} * kSide + x] = 0xFF000000u | mix(16) | mix(8) | mix(0);
        }
      graphics::Surface s;
      s.pixels = composed_.view(), s.width = s.height = s.pitch = kSide;
      painter.image(s, {0, 0, kSide, kSide}, left + (kSlot - static_cast<int32_t>(kSide)) / 2 + (down ? 1 : 0), top + (down ? 1 : 0));
    }
    if (focused() && selected_ == static_cast<int32_t>(i) && bounds_.height > 4) painter.focus_frame({left + 2, 2, kSlot - 4, bounds_.height - 4});
  }
}

void RemoteTrayIcons::on_mouse_down(const gui::MouseArgs& args) {
  if (args.button != gui::MouseButton::Left && args.button != gui::MouseButton::Right) return;
  pressed_ = at(args.x);
  pressed_button_ = args.button;
  if (pressed_ >= 0) selected_ = pressed_;
  invalidate();
}

void RemoteTrayIcons::on_mouse_up(const gui::MouseArgs& args) {
  const int32_t was = pressed_;
  pressed_ = -1;
  invalidate();
  if (was < 0 || args.button != pressed_button_ || at(args.x) != was || args.y < 0 || args.y >= static_cast<int32_t>(bounds_.height)) return;
  act(was, args.button == gui::MouseButton::Left ? Action::Select : Action::Context);
}

void RemoteTrayIcons::on_mouse_move(const gui::MouseArgs& args) {
  const int32_t now = args.y >= 0 && args.y < static_cast<int32_t>(bounds_.height) ? at(args.x) : -1;
  if (now == hovered_) return;
  hovered_ = now;
  update_hint();
}

void RemoteTrayIcons::on_mouse_leave() {
  hovered_ = -1;
  if (pressed_ >= 0) {
    pressed_ = -1;
    invalidate();
  }
  update_hint();
}

void RemoteTrayIcons::on_focus_changed(bool) {
  invalidate();
  update_hint();
}

// Left and Right (Home, End) go from icon to icon; Space or Enter is a click, Shift+F10 or the Menu key the secondary click.
bool RemoteTrayIcons::on_key(const gui::KeyArgs& args) {
  namespace key = hardware::key;
  const int32_t n = static_cast<int32_t>(items_.count());
  if (n == 0) return false;
  const bool shift = (args.modifiers & hardware::modifier::kShift) != 0;
  int32_t to = selected_;
  switch (args.usage) {
    case key::kLeft: to = selected_ > 0 ? selected_ - 1 : 0; break;
    case key::kRight: to = selected_ + 1 < n ? selected_ + 1 : n - 1; break;
    case 0x4A: to = 0; break;       // Home
    case 0x4D: to = n - 1; break;   // End
    case key::kSpace:
    case key::kEnter:
    case key::kKeypadEnter:
      act(selected_, Action::KeySelect);
      return true;
    case 0x65:   // the Menu key
      act(selected_, Action::KeyContext);
      return true;
    default:
      if (args.usage == key::kF1 + 9 && shift) {
        act(selected_, Action::KeyContext);
        return true;
      }
      return false;
  }
  if (to != selected_) {
    selected_ = to;
    invalidate();
    update_hint();
  }
  return true;
}

// --- one connection ---------------------------------------------------------------------------------------------------------------------------

RemoteAppHost::RemoteAppHost(allocators::IAllocator& allocator) : allocator_(allocator), session_(allocator), windows_(allocator), tray_(allocator) {
  tray_.on_action(&RemoteAppHost::on_tray_action, this);
}

bool RemoteAppHost::attach(RemoteApps* model) {
  if (!model) return false;
  if (session_.has_model()) return false;   // (another connection's windows are shown here)
  session_.set_model(model);
  return true;
}

void RemoteAppHost::detach(RemoteApps* model) {
  if (shows(model)) session_.set_model(nullptr);
}

bool RemoteAppHost::shows(const RemoteApps* model) const {
  bool same = false;
  (void)session_.with_model([&](RemoteApps& m) { same = &m == model; });
  return same;
}

void RemoteAppHost::on_tray_action(void* self, uint32_t window, uint32_t id, uint32_t version, RemoteTrayIcons::Action action) {
  using Action = RemoteTrayIcons::Action;
  auto& h = *static_cast<RemoteAppHost*>(self);
  // What Windows tells a notification icon's window (MS-RDPERP 3.2.5.2.7): the button messages, and for a version 3 or later icon the
  // selection and context-menu messages; the keyboard's for those as NIN_KEYSELECT and WM_CONTEXTMENU.
  (void)h.session_.with_model([&](RemoteApps& m) {
    const bool modern = version >= 3;
    switch (action) {
      case Action::Select:
        (void)(m.notify_event(window, id, rail::kWmLButtonDown) && m.notify_event(window, id, rail::kWmLButtonUp) &&
               (!modern || m.notify_event(window, id, rail::kNinSelect)));
        break;
      case Action::KeySelect:
        if (modern) (void)m.notify_event(window, id, rail::kNinKeySelect);
        else (void)(m.notify_event(window, id, rail::kWmLButtonDown) && m.notify_event(window, id, rail::kWmLButtonUp));
        break;
      case Action::Context:
        (void)(m.notify_event(window, id, rail::kWmRButtonDown) && m.notify_event(window, id, rail::kWmRButtonUp) &&
               (!modern || m.notify_event(window, id, rail::kWmContextMenu)));
        break;
      case Action::KeyContext:
        if (modern) (void)m.notify_event(window, id, rail::kWmContextMenu);
        else (void)(m.notify_event(window, id, rail::kWmRButtonDown) && m.notify_event(window, id, rail::kWmRButtonUp));
        break;
    }
  });
}

void RemoteAppHost::on_balloon_click(void* self, gui::Control&) {
  auto& h = *static_cast<RemoteAppHost*>(self);
  (void)h.session_.with_model([&](RemoteApps& m) { (void)m.notify_event(h.balloon_window_, h.balloon_id_, rail::kNinBalloonUserClick); });
}

bool RemoteAppHost::pump(gui::WindowManager& manager, gui::ToastCenter* toasts) {
  if (!session_set_) {
    windows_.set_session(&session_, &manager);
    session_set_ = true;
  }
  windows_.pump(manager);
  // The tray: its icons copied out when they changed.
  List<UniquePointer<RemoteTrayIcons::Icon>> icons(allocator_);
  uint64_t signature = 0;
  bool have = false;
  String title(allocator_), text(allocator_);
  bool balloon = false;
  uint32_t balloon_flags = 0, balloon_timeout = 0;
  (void)session_.with_model([&](RemoteApps& m) {
    have = true;
    List<network::remote::rdp::RemoteNotifyIcon> list(allocator_);
    m.notify_icons(&list);
    signature = list.count();
    for (const auto& n : list) signature = signature * 1000003u + n.serial;
    if (signature != tray_serial_) {
      for (const auto& n : list) {
        UniquePointer<RemoteTrayIcons::Icon> icon = UniquePointer<RemoteTrayIcons::Icon>::make(allocator_, allocator_);
        if (!icon) [[unlikely]] break;
        icon->window = n.window, icon->id = n.id, icon->version = n.version;
        if (!m.notify_icon(n.window, n.id, &icon->tip, &icon->argb, &icon->width, &icon->height)) continue;
        if (!icons.push_back(util::move(icon))) [[unlikely]] break;
      }
    }
    balloon = m.take_balloon(&balloon_window_, &balloon_id_, &title, &text, &balloon_timeout, &balloon_flags);
    if (balloon) (void)m.notify_event(balloon_window_, balloon_id_, rail::kNinBalloonShow);
  });
  if (!have) signature = 0;
  if (balloon && toasts) {
    const uint32_t kind = balloon_flags & 0x0F;
    const gui::NoticeKind notice = kind == rail::kBalloonError ? gui::NoticeKind::Error : kind == rail::kBalloonWarning ? gui::NoticeKind::Warning
                                                                                                                       : gui::NoticeKind::Information;
    // (Windows keeps a balloon between 10 and 30 seconds whatever the program asks)
    const uint32_t duration = balloon_timeout < 10000 ? 10000 : balloon_timeout > 30000 ? 30000 : balloon_timeout;
    (void)toasts->post(title.view(), text.view(), notice, duration, gui::Handler{&RemoteAppHost::on_balloon_click, this});
  }
  if (signature == tray_serial_) return false;
  tray_serial_ = signature;
  gui::UiGuard lock(&manager);
  const int32_t before = tray_.wanted_width();
  tray_.set_icons(icons);
  return tray_.wanted_width() != before;
}

// --- RemoteAppDesktop ---------------------------------------------------------------------------------------------------------------------

RemoteAppDesktop::RemoteAppDesktop(allocators::IAllocator& allocator) {
  for (UniquePointer<RemoteAppHost>& host : hosts_) host = UniquePointer<RemoteAppHost>::make(allocator, allocator);
}

void RemoteAppDesktop::add_to_tray(gui::Panel& tray, gui::Handler hint) {
  for (UniquePointer<RemoteAppHost>& host : hosts_) {
    if (!host) [[unlikely]] continue;
    RemoteTrayIcons& icons = host->tray();
    icons.set_dock(gui::DockStyle::Left);
    icons.set_size(0, 0);
    icons.set_visible(false);
    icons.on_hint_changed(hint);
    tray.add(&icons);
  }
}

void RemoteAppDesktop::remove_from_tray(gui::Panel& tray) {
  for (UniquePointer<RemoteAppHost>& host : hosts_)
    if (host) (void)tray.remove(&host->tray());
}

int32_t RemoteAppDesktop::tray_width() const {
  int32_t width = 0;
  for (const UniquePointer<RemoteAppHost>& host : hosts_)
    if (host) width += host->tray().wanted_width();
  return width;
}

bool RemoteAppDesktop::pump() {
  if (!manager_) return false;
  bool changed = false;
  for (UniquePointer<RemoteAppHost>& host : hosts_) {
    if (!host || !host->pump(*manager_, toasts_)) continue;
    changed = true;
    gui::UiGuard lock(manager_);
    RemoteTrayIcons& icons = host->tray();
    icons.set_size(icons.wanted_width(), 0);
    icons.set_visible(icons.count() > 0);
  }
  return changed;
}

void RemoteAppDesktop::tap_key(const hardware::KeyEvent& event, uint8_t modifiers) {
  for (UniquePointer<RemoteAppHost>& host : hosts_)
    if (host) host->windows().tap_key(event, modifiers);
}

void RemoteAppDesktop::tap_mouse(const hardware::MouseEvent& event, int32_t* x, int32_t* y) {
  for (UniquePointer<RemoteAppHost>& host : hosts_)
    if (host) host->windows().tap_mouse(event, x, y);
}

void RemoteAppDesktop::set_monitors(ArrayView<const gui::Rect2D> regions, ArrayView<const gui::Rect2D> areas) {
  for (UniquePointer<RemoteAppHost>& host : hosts_)
    if (host) host->windows().set_monitors(regions, areas);
}

bool RemoteAppDesktop::show_remote_apps(RemoteApps& apps) {
  for (UniquePointer<RemoteAppHost>& host : hosts_)
    if (host && host->shows(&apps)) return true;
  for (UniquePointer<RemoteAppHost>& host : hosts_)
    if (host && !host->in_use() && host->attach(&apps)) return true;
  return false;   // (all kMaxConnections are in use)
}

void RemoteAppDesktop::hide_remote_apps(RemoteApps& apps) {
  for (UniquePointer<RemoteAppHost>& host : hosts_)
    if (host) host->detach(&apps);
}

void RemoteAppDesktop::remote_apps_area(uint32_t* width, uint32_t* height) {
  *width = *height = 0;
  if (!manager_) return;
  gui::UiGuard lock(manager_);
  // (the frames are placed in the manager's coordinates, which are the remote desktop's: see RemoteAppSession::set_display)
  const gui::Rect2D bounds = manager_->bounds();
  *width = bounds.width;
  *height = bounds.height;
}

}  // namespace desktop
