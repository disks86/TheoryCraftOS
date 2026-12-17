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

#include "Desktop/RemoteDesktop.hpp"
#include "Gui/NoticeDialog.hpp"
#include "Gui/Painter.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Kernel/Clipboard.hpp"
#include "Kernel/Thread.hpp"
#include "Network/RemoteDesktop/Rdp/RdpRail.hpp"

namespace desktop {

using namespace gui;
using network::remote::CredentialFields;
using network::remote::Credentials;
using network::remote::IdentityQuestion;
using network::remote::PasswordChangeQuestion;
using network::remote::Protocol;
using network::remote::RemoteSession;
using network::remote::SessionError;
using network::remote::SessionSettings;
using network::remote::SessionState;

namespace {

constexpr uint8_t kHomeKey = 0x4A;   // (HID usage: Home)
constexpr uint8_t kCtrl = hardware::modifier::kLeftControl | hardware::modifier::kRightControl;
constexpr uint8_t kAlt = hardware::modifier::kLeftAlt | hardware::modifier::kRightAlt;
constexpr uint32_t kMaxComputerBytes = 300, kMaxUserBytes = 256;

// "host", "host:port", "[address]:port" or a bare IPv6 address -> the host and the port (0: the protocol's). False if the port is not a number
// from 1 to 65535 or there is no host.
bool split_computer(StringView text, StringView* host, uint16_t* port) {
  while (!text.empty() && text[0] == ' ') text = text.substr(1);
  while (!text.empty() && text[text.size() - 1] == ' ') text = text.first(text.size() - 1);
  StringView port_text;
  if (!text.empty() && text[0] == '[') {
    const uint64_t close = text.find(']');
    if (close == StringView::npos) return false;
    *host = text.substr(1, close - 1);
    StringView rest = text.substr(close + 1);
    if (!rest.empty()) {
      if (rest[0] != ':') return false;
      port_text = rest.substr(1);
    }
  } else {
    const uint64_t colon = text.find(':');
    if (colon != StringView::npos && text.find(':', colon + 1) == StringView::npos) {   // (one colon: a port; more: an IPv6 address)
      *host = text.first(colon);
      port_text = text.substr(colon + 1);
    } else {
      *host = text;
    }
  }
  if (host->empty()) return false;
  *port = 0;
  if (port_text.empty()) return true;
  uint32_t value = 0;
  for (char c : port_text) {
    if (uint32_t(c - '0') >= 10 || value > 6553) return false;
    value = value * 10 + uint32_t(c - '0');
  }
  if (value == 0 || value > 65535) return false;
  *port = static_cast<uint16_t>(value);
  return true;
}

}  // namespace

// --- the screen ------------------------------------------------------------------------------------------------------------------------

RemoteScreenView::RemoteScreenView(allocators::IAllocator& allocator, RemoteDesktop& owner)
    : Control(allocator), owner_(owner), message_(allocator), cursor_pixels_(allocator), scaler_(allocator), scaled_pixels_(allocator) {}

void RemoteScreenView::set_session(RemoteSession* session) {
  UiGuard lock(this);
  session_ = session;
  buttons_ = 0;
  for (uint8_t& b : held_) b = 0;
  cursor_custom_ = cursor_hidden_ = false;
  cursor_serial_ = 0;
  scroll_x_ = scroll_y_ = 0;
  pending_all_ = true;
  pending_ = {};
  picture_ = {};
  invalidate();
}

void RemoteScreenView::set_message(StringView message) {
  UiGuard lock(this);
  if (message_.view() == message) return;
  (void)message_.assign(message);
  invalidate();
}

void RemoteScreenView::set_scroll(int32_t x, int32_t y) {
  UiGuard lock(this);
  if (x == scroll_x_ && y == scroll_y_) return;
  scroll_x_ = x < 0 ? 0 : x;
  scroll_y_ = y < 0 ? 0 : y;
  invalidate();
}

void RemoteScreenView::update_cursor() {
  UiGuard lock(this);
  if (!session_ || session_->cursor_serial() == cursor_serial_) return;
  cursor_serial_ = session_->cursor_serial();
  network::remote::RemoteCursor cursor(allocator());
  cursor_custom_ = session_->copy_cursor(&cursor);
  cursor_hidden_ = cursor_custom_ && cursor.hidden;
  cursor_pixels_.clear();
  if (cursor_custom_ && !cursor_hidden_) {
    if (!cursor_pixels_.append(cursor.pixels.view())) [[unlikely]] {
      cursor_custom_ = false;   // (out of memory: the normal pointer)
    } else {
      cursor_width_ = cursor.width;
      cursor_height_ = cursor.height;
      cursor_hot_ = {static_cast<int32_t>(cursor.hot_x), static_cast<int32_t>(cursor.hot_y)};
    }
  }
}

bool RemoteScreenView::wants_raw_keys() const {
  return session_ && session_->state() == SessionState::Connected && !session_->view_only();
}

void RemoteScreenView::on_raw_key(const KeyArgs& args, bool pressed) {
  if (!session_) return;
  if (pressed && owner_.window_shortcut(args)) return;   // Ctrl+Alt+Page Up / Page Down: the view (the keys are not sent)
  if (pressed && args.usage == kHomeKey && (args.modifiers & kCtrl) && (args.modifiers & kAlt)) {   // Ctrl+Alt+Home: the keyboard back
    owner_.release_keyboard();
    return;
  }
  uint8_t& bits = held_[args.usage >> 3];
  const uint8_t bit = static_cast<uint8_t>(1u << (args.usage & 7));
  if (!pressed && !(bits & bit)) return;   // (a release whose press went elsewhere: a desktop shortcut, or before the focus came)
  bits = pressed ? (bits | bit) : (bits & ~bit);
  session_->key(args.usage, pressed, args.modifiers);
}

bool RemoteScreenView::on_key(const KeyArgs& args) {
  // Not connected (or view only): the keys that make sense here.
  if (args.usage == hardware::key::kEnter && session_ && session_->state() == SessionState::Disconnected) return owner_.reconnect();
  return false;
}

void RemoteScreenView::release_keys() {
  UiGuard lock(this);
  for (uint32_t i = 0; i < 256; ++i) {
    if (!(held_[i >> 3] & (1u << (i & 7)))) continue;
    if (session_) session_->key(static_cast<uint8_t>(i), false, 0);
  }
  for (uint8_t& b : held_) b = 0;
  if (buttons_ && session_) session_->pointer(last_x_, last_y_, 0);   // (buttons held when the focus went: let go of them where the pointer is)
  buttons_ = 0;
}

void RemoteScreenView::on_focus_changed(bool focused) {
  if (!focused) release_keys();
  else send_lock_keys();
  invalidate();
}

void RemoteScreenView::send_lock_keys() {
  UiGuard lock(this);
  const Window* w = window();
  if (!w || !session_ || session_->state() != SessionState::Connected || session_->view_only()) return;
  session_->sync_locks(w->caps_lock(), w->num_lock(), w->scroll_lock());
}

// --- scaling

void RemoteScreenView::set_scaled(bool scaled) {
  UiGuard lock(this);
  if (scaled == scaled_) return;
  scaled_ = scaled;
  pending_all_ = true;
  pending_ = {};
  picture_ = {};
  if (!scaled) scaled_pixels_.clear();
  invalidate();
}

void RemoteScreenView::add_damage(const Rect2D& damage) {
  UiGuard lock(this);
  if (!damage.width || !damage.height) return;
  if (!pending_.width || !pending_.height) {
    pending_ = damage;
    return;
  }
  const int64_t left = damage.x < pending_.x ? damage.x : pending_.x, top = damage.y < pending_.y ? damage.y : pending_.y;
  const int64_t right_a = int64_t{damage.x} + damage.width, right_b = int64_t{pending_.x} + pending_.width;
  const int64_t bottom_a = int64_t{damage.y} + damage.height, bottom_b = int64_t{pending_.y} + pending_.height;
  const int64_t right = right_a > right_b ? right_a : right_b, bottom = bottom_a > bottom_b ? bottom_a : bottom_b;
  pending_ = {static_cast<int32_t>(left), static_cast<int32_t>(top), static_cast<uint32_t>(right - left), static_cast<uint32_t>(bottom - top)};
}

bool RemoteScreenView::update_scaled(network::remote::RemoteFramebuffer& fb) {
  uint32_t width = 0, height = 0;
  RemoteScreenScaler::fit(fb.width(), fb.height(), bounds().width, bounds().height, &width, &height);
  if (!width || !height) {
    picture_ = {};
    return false;
  }
  // A new size of the remote screen or of the view: new tables, and all of the picture made again.
  if (!scaler_.configured_for(fb.width(), fb.height(), width, height) || fb.generation() != scaled_generation_) {
    if (!scaler_.configure(fb.width(), fb.height(), width, height) || !scaled_pixels_.resize(uint64_t{width} * height)) [[unlikely]] {
      picture_ = {};
      return false;
    }
    scaled_generation_ = fb.generation();
    pending_all_ = true;
  }
  const Rect2D area = pending_all_ ? Rect2D{0, 0, width, height} : scaler_.affected(pending_);
  const graphics::Surface surface = fb.surface();
  if (!scaler_.scale(surface.pixels, surface.pitch, scaled_pixels_.view(), area)) [[unlikely]] {
    picture_ = {};
    return false;
  }
  pending_all_ = false;
  pending_ = {};
  picture_ = {static_cast<int32_t>((bounds().width - width) / 2), static_cast<int32_t>((bounds().height - height) / 2), width, height};
  return true;
}

bool RemoteScreenView::to_remote(int32_t x, int32_t y, int32_t* remote_x, int32_t* remote_y) const {
  if (!scaled_) {   // (at the actual size: the pixel under the pointer, scrolled)
    *remote_x = x + scroll_x_;
    *remote_y = y + scroll_y_;
    return true;
  }
  const Rect2D p = picture_;
  if (!p.width || !p.height) {
    *remote_x = *remote_y = 0;
    return false;
  }
  const int32_t lx = x - p.x, ly = y - p.y;
  const bool inside = static_cast<uint32_t>(lx) < p.width && static_cast<uint32_t>(ly) < p.height;
  scaler_.source_pixel(lx, ly, remote_x, remote_y);   // (clamped: a pointer in the letterbox is at the picture's edge)
  return inside;
}

void RemoteScreenView::paint(Painter& painter) {
  const Rect2D area{0, 0, bounds().width, bounds().height};
  const int32_t aw = static_cast<int32_t>(area.width), ah = static_cast<int32_t>(area.height);
  auto rect = [](int32_t x, int32_t y, int32_t w, int32_t h) { return Rect2D{x, y, static_cast<uint32_t>(w > 0 ? w : 0), static_cast<uint32_t>(h > 0 ? h : 0)}; };
  const Theme& theme = painter.theme();
  if (!session_) {
    painter.fill(area, theme.shadow);
    painter.text_centered(area, message_.view(), theme.highlight);
    return;
  }
  network::remote::RemoteFramebuffer& fb = session_->framebuffer();
  int32_t width = 0, height = 0;
  if (scaled_) {
    // Scaled: what changed is scaled into the picture (with the framebuffer locked), which is then copied as it is; the letterbox around it.
    bool shown = false;
    {
      kernel::ScopedMutex lock(fb.mutex());
      width = static_cast<int32_t>(fb.width());
      height = static_cast<int32_t>(fb.height());
      shown = width && height && update_scaled(fb);
    }
    const Rect2D p = shown ? picture_ : Rect2D{};
    if (shown) {
      graphics::Surface picture;
      picture.pixels = scaled_pixels_.view();
      picture.width = picture.pitch = p.width;
      picture.height = p.height;
      painter.image(picture, {0, 0, p.width, p.height}, p.x, p.y);
      const int32_t pw = static_cast<int32_t>(p.width), ph = static_cast<int32_t>(p.height);
      painter.fill(rect(0, 0, p.x, ah), theme.shadow);
      painter.fill(rect(p.x + pw, 0, aw - p.x - pw, ah), theme.shadow);
      painter.fill(rect(p.x, 0, pw, p.y), theme.shadow);
      painter.fill(rect(p.x, p.y + ph, pw, ah - p.y - ph), theme.shadow);
    } else {
      painter.fill(area, theme.shadow);
    }
  } else {
    {
      kernel::ScopedMutex lock(fb.mutex());
      width = static_cast<int32_t>(fb.width());
      height = static_cast<int32_t>(fb.height());
      if (width && height) {
        const graphics::Surface surface = fb.surface();
        const int32_t sx = scroll_x_ < width ? scroll_x_ : 0, sy = scroll_y_ < height ? scroll_y_ : 0;
        const int32_t w = width - sx < aw ? width - sx : aw, h = height - sy < ah ? height - sy : ah;
        painter.image(surface, rect(sx, sy, w, h), 0, 0);
      }
    }
    // Outside the remote screen.
    const int32_t shown_w = width - scroll_x_ > 0 ? width - scroll_x_ : 0, shown_h = height - scroll_y_ > 0 ? height - scroll_y_ : 0;
    if (shown_w < aw) painter.fill(rect(shown_w, 0, aw - shown_w, ah), theme.shadow);
    if (shown_h < ah) painter.fill(rect(0, shown_h, aw, ah - shown_h), theme.shadow);
  }
  // The message while there is no picture yet.
  if ((!width || !height || session_->state() != SessionState::Connected) && !message_.empty()) {
    const int32_t text_w = Painter::text_width(message_.view()) + 24;
    const Rect2D box = rect((aw - text_w) / 2, ah / 2 - 14, text_w, 28);
    painter.fill(box, theme.face);
    painter.bevel(box, false);
    painter.text_centered(box, message_.view(), theme.text);
  }
  if (focused()) painter.focus_frame(rect(1, 1, aw - 2, ah - 2));
}

void RemoteScreenView::send_pointer(int32_t x, int32_t y) {
  (void)to_remote(x, y, &last_x_, &last_y_);   // (in the letterbox: the nearest edge of the picture)
  if (session_ && !session_->view_only()) session_->pointer(last_x_, last_y_, buttons_);
}

uint8_t RemoteScreenView::button_bit(MouseButton button) {
  switch (button) {
    case MouseButton::Left: return network::remote::button::kLeft;
    case MouseButton::Right: return network::remote::button::kRight;
    case MouseButton::Middle: return network::remote::button::kMiddle;
    case MouseButton::None: break;
  }
  return 0;
}

void RemoteScreenView::on_mouse_move(const MouseArgs& args) { send_pointer(args.x, args.y); }

void RemoteScreenView::on_mouse_down(const MouseArgs& args) {
  if (Window* w = window()) w->set_focus(this);
  int32_t x = 0, y = 0;
  if (!to_remote(args.x, args.y, &x, &y)) return;   // (a click in the letterbox goes nowhere)
  buttons_ = static_cast<uint8_t>(buttons_ | button_bit(args.button));
  send_pointer(args.x, args.y);
}

void RemoteScreenView::on_mouse_up(const MouseArgs& args) {
  const uint8_t bit = button_bit(args.button);
  if (scaled_ && !(buttons_ & bit)) return;   // (its press was in the letterbox)
  buttons_ = static_cast<uint8_t>(buttons_ & ~bit);
  send_pointer(args.x, args.y);
}

void RemoteScreenView::on_mouse_wheel(const MouseArgs& args) {
  if (!session_ || session_->view_only() || (!args.wheel && !args.wheel_x)) return;
  int32_t x = 0, y = 0;
  if (!to_remote(args.x, args.y, &x, &y)) return;
  session_->wheel(x, y, buttons_, args.wheel, args.wheel_x);
}

CursorShape RemoteScreenView::cursor_shape(int32_t, int32_t) const {
  if (!session_ || session_->state() != SessionState::Connected || !cursor_custom_) return CursorShape::Arrow;
  return cursor_hidden_ ? CursorShape::Hidden : CursorShape::Image;
}

bool RemoteScreenView::cursor_image(graphics::Surface* image, Point* hot) const {
  if (!cursor_custom_ || cursor_hidden_ || cursor_pixels_.count() == 0) return false;
  image->pixels = cursor_pixels_.view();
  image->width = cursor_width_;
  image->height = cursor_height_;
  image->pitch = cursor_width_;
  image->format = graphics::Format::B8G8R8A8Unorm;
  *hot = cursor_hot_;
  return true;
}

// --- the window ----------------------------------------------------------------------------------------------------------------------

RemoteDesktop::RemoteDesktop(allocators::IAllocator& allocator)
    : Frame(allocator), menu_(allocator), connect_row_(allocator), status_bar_(allocator), screen_area_(allocator), protocol_label_(allocator), computer_label_(allocator),
      user_label_(allocator), status_(allocator), security_(allocator), protocol_(allocator), computer_(allocator), user_(allocator), connect_(allocator),
      disconnect_(allocator), screen_(allocator, *this), hscroll_(allocator, Orientation::Horizontal), vscroll_(allocator, Orientation::Vertical), credentials_(allocator),
      identity_(allocator), print_dialog_(allocator), settings_(allocator), clear_question_(allocator), last_computer_(allocator), last_user_(allocator), host_text_(allocator),
      title_text_(allocator), program_dialog_(allocator), last_program_(allocator), last_arguments_(allocator), last_folder_(allocator),
      question_user_(allocator), question_note_(allocator), answer_user_(allocator), answer_password_(allocator) {
  set_title("Remote Desktop");
  set_bounds({60, 40, 1060, 820});
  set_padding(Insets::all(4));
  set_minimize_enabled(true);

  for (uint32_t i = 0; i < RemoteDesktopSettings::kMaxRecent; ++i) recent_slots_[i] = {this, i};
  print_prompts_.set_notify(&RemoteDesktop::on_print_prompts, this);
  build_menus();

  // The row that connects: the protocol, the computer, who signs in.
  connect_row_.set_dock(DockStyle::Top);
  connect_row_.set_size(0, Painter::kGlyphHeight + 14);
  connect_row_.set_padding(Insets::all(3));
  protocol_label_.set_text("Protocol:");
  computer_label_.set_text("Computer:");
  user_label_.set_text("User name:");
  protocol_.add_item("RDP (Remote Desktop)");
  protocol_.add_item("VNC");
  protocol_.set_selected_index(0);
  computer_.set_max_length(kMaxComputerBytes);
  user_.set_max_length(kMaxUserBytes);
  connect_.set_text("Connect");
  disconnect_.set_text("Disconnect");
  connect_.on_click({&call_bool<&RemoteDesktop::connect_now>, this});
  disconnect_.on_click({&call<&RemoteDesktop::disconnect>, this});
  struct Part {
    Control* control;
    int32_t width;
  };
  // (Widths from the text and the font, so translated labels have room.)
  constexpr int32_t g = Painter::kGlyphWidth;
  const Part row[] = {{&protocol_label_, Painter::text_width("Protocol:") + g},   {&protocol_, 22 * g},
                      {&computer_label_, Painter::text_width("Computer:") + g},   {&computer_, 30 * g},
                      {&user_label_, Painter::text_width("User name:") + g},      {&user_, 22 * g},
                      {&connect_, Painter::text_width("Connect") + 3 * g},         {&disconnect_, Painter::text_width("Disconnect") + 3 * g}};
  for (const Part& part : row) {
    part.control->set_dock(DockStyle::Left);
    part.control->set_size(part.width, 0);
    connect_row_.add(part.control);
  }

  status_bar_.set_style(PanelStyle::Sunken);
  status_bar_.set_dock(DockStyle::Bottom);
  status_bar_.set_size(0, Painter::kGlyphHeight + 6);
  security_.set_dock(DockStyle::Right);
  security_.set_size(42 * Painter::kGlyphWidth, 0);
  status_.set_dock(DockStyle::Fill);
  status_bar_.add(&security_);
  status_bar_.add(&status_);

  // The screen, with scroll bars for a screen larger than the window.
  screen_area_.set_dock(DockStyle::Fill);
  screen_area_.set_style(PanelStyle::Sunken);
  hscroll_.set_dock(DockStyle::Bottom);
  hscroll_.set_size(0, ScrollBar::kThickness);
  vscroll_.set_dock(DockStyle::Right);
  vscroll_.set_size(ScrollBar::kThickness, 0);
  hscroll_.set_step(32);
  vscroll_.set_step(32);
  hscroll_.on_value_changed(Handler::immediate(&call<&RemoteDesktop::update_scroll>, this));
  vscroll_.on_value_changed(Handler::immediate(&call<&RemoteDesktop::update_scroll>, this));
  screen_.set_dock(DockStyle::Fill);
  screen_area_.add(&hscroll_);
  screen_area_.add(&vscroll_);
  screen_area_.add(&screen_);

  add(&menu_);
  add(&connect_row_);
  add(&status_bar_);
  add(&screen_area_);   // Fill goes last

  screen_.set_message("Type the name or address of a computer and choose Connect.");
  say("Not connected.");
  update_commands();
}

RemoteDesktop::~RemoteDesktop() { end_session(); }

void RemoteDesktop::build_menus() {
  menu_.set_dock(DockStyle::Top);
  menu_.set_size(0, Painter::kGlyphHeight + 6);
  menu_.on_opening(Handler::immediate(&call<&RemoteDesktop::menus_opening>, this));
  if (Menu* file = menu_.add_menu("File")) {
    connect_item_ = file->add_item("Connect", {&call_bool<&RemoteDesktop::connect_now>, this});
    disconnect_item_ = file->add_item("Disconnect", {&call<&RemoteDesktop::disconnect>, this});
    reconnect_item_ = file->add_item("Reconnect", {&call_bool<&RemoteDesktop::reconnect>, this});
    program_item_ = file->add_item("Start Remote Program...", {&call<&RemoteDesktop::start_remote_program>, this});
    // The recent connections go after this separator, numbered (rebuild_recent_items()).
    recent_separator_ = file->add_separator();
    clear_recent_item_ = file->add_item("Clear Recent Connections", {&call<&RemoteDesktop::clear_recent>, this});
    file->add_separator();
    file->add_item("Close", {&call<&RemoteDesktop::close_now>, this});
  }
  if (Menu* view = menu_.add_menu("View")) {
    focus_item_ = view->add_item("Remote Screen", {&call<&RemoteDesktop::focus_screen>, this});
    view->add_separator();
    // (Ctrl+Alt with a navigation key: no keyboard layout types with it, and it works while the remote screen has the keyboard, as
    // Ctrl+Alt+Home does.)
    actual_size_item_ = view->add_item("Actual Size", {&call<&RemoteDesktop::show_actual_size>, this}, "Ctrl+Alt+Page Up");
    scale_item_ = view->add_item("Scale to Window", {&call<&RemoteDesktop::scale_to_window>, this}, "Ctrl+Alt+Page Down");
    if (actual_size_item_) actual_size_item_->radio = true;
    if (scale_item_) scale_item_->radio = true;
    view->add_separator();
    refresh_item_ = view->add_item("Refresh Screen", {&call<&RemoteDesktop::refresh_screen>, this});
  }
  if (Menu* keys = menu_.add_menu("Keyboard")) {
    cad_item_ = keys->add_item("Send Ctrl+Alt+Del", {&call<&RemoteDesktop::send_ctrl_alt_del>, this});
    release_item_ = keys->add_item("Release Keyboard", {&call<&RemoteDesktop::release_keyboard>, this}, "Ctrl+Alt+Home");
  }
  if (Menu* options = menu_.add_menu("Options")) {
    clipboard_item_ = options->add_item("Share Clipboard", {&call<&RemoteDesktop::toggle_clipboard>, this});
    view_only_item_ = options->add_item("View Only", {&call<&RemoteDesktop::toggle_view_only>, this});
    sound_item_ = options->add_item("Play Remote Sound", {&call<&RemoteDesktop::toggle_sound>, this});
    microphone_item_ = options->add_item("Use Microphone", {&call<&RemoteDesktop::toggle_microphone>, this});
    desktop_item_ = options->add_item("Share Desktop Folder", {&call<&RemoteDesktop::toggle_desktop_folder>, this});
    printers_item_ = options->add_item("Share Printers", {&call<&RemoteDesktop::toggle_printers>, this});
    smart_cards_item_ = options->add_item("Share Smart Cards", {&call<&RemoteDesktop::toggle_smart_cards>, this});
    ports_item_ = options->add_item("Share Serial Ports", {&call<&RemoteDesktop::toggle_ports>, this});
  }
  if (Menu* help = menu_.add_menu("Help")) help->add_item("About Remote Desktop", {&call<&RemoteDesktop::about>, this});
}

void RemoteDesktop::notify(NoticeKind kind, StringView text) { static_cast<void>(NoticeDialog::post(notices_, manager(), kind, text, "Remote Desktop")); }

void RemoteDesktop::about() {
  static_cast<void>(NoticeDialog::post(notices_, manager(), NoticeKind::Information,
                                       "Remote Desktop shows the screen of another computer and works it with this keyboard and mouse, over RDP (Remote Desktop "
                                       "Protocol) or VNC. It is part of TheoryCraftOS.",
                                       "About Remote Desktop"));
}

bool RemoteDesktop::connected() const { return session_ && session_->state() != SessionState::Disconnected; }

kernel::Clipboard* RemoteDesktop::clipboard_to_use() {
  if (system_clipboard_) return system_clipboard_;
  Window* w = window();
  return w ? w->clipboard() : nullptr;
}

void RemoteDesktop::say(StringView text) { status_.set_text(text); }

bool RemoteDesktop::connect(Protocol protocol, StringView computer, StringView user) { return start_session(protocol, computer, user, false); }

bool RemoteDesktop::connect_program(StringView computer, StringView user, StringView program, StringView arguments, StringView folder) {
  if (program.empty()) [[unlikely]] {
    say("Type the program to start on the remote computer.");
    return false;
  }
  if (!remote_app_desktop_) {   // (before anything is kept: nothing was started)
    say("RemoteApp programs can only be started from the desktop's Remote Desktop.");
    notify(NoticeKind::Error, "RemoteApp programs can only be started from the desktop's Remote Desktop, whose programs' windows go on the desktop.");
    return false;
  }
  if (!last_program_.assign(program) || !last_arguments_.assign(arguments) || !last_folder_.assign(folder)) [[unlikely]] {
    say("Out of memory.");
    return false;
  }
  return start_session(Protocol::Rdp, computer, user, true);
}

void RemoteDesktop::start_remote_program() {
  WindowManager* wm = manager();
  if (!wm || program_dialog_.showing()) return;
  (void)program_dialog_.show(*wm, last_computer_.empty() ? computer_.text() : last_computer_.view(), last_computer_.empty() ? user_.text() : last_user_.view(),
                             last_program_.view(), last_arguments_.view(), last_folder_.view(), {&RemoteDesktop::on_program_dialog_done, this});
}

void RemoteDesktop::on_program_dialog_done(void* self, Control&) {
  auto* r = static_cast<RemoteDesktop*>(self);
  RemoteProgramDialog& d = r->program_dialog_;
  if (!d.accepted()) return;
  String computer(r->allocator()), user(r->allocator()), program(r->allocator()), arguments(r->allocator()), folder(r->allocator());
  if (!computer.assign(d.computer()) || !user.assign(d.user()) || !program.assign(d.program()) || !arguments.assign(d.arguments()) || !folder.assign(d.folder()))
      [[unlikely]]
    return;
  r->protocol_.set_selected_index(0);
  r->computer_.set_text(computer.view());
  r->user_.set_text(user.view());
  (void)r->connect_program(computer.view(), user.view(), program.view(), arguments.view(), folder.view());
}

bool RemoteDesktop::start_session(Protocol protocol, StringView computer, StringView user, bool program) {
  StringView host;
  uint16_t port = 0;
  if (!split_computer(computer, &host, &port)) {
    const StringView text = computer.empty() ? StringView("Type the name or address of the computer to connect to in the Computer box.")
                                             : StringView("The computer must be a name or an address, with a port from 1 to 65535 after a colon if it is not the usual one.");
    say(text);
    if (Window* w = window()) w->set_focus(&computer_);   // (before the message, which takes the focus and gives it back when closed)
    notify(NoticeKind::Error, text);
    return false;
  }
  if (!environment_ || !environment_->network || !environment_->random) {
    say("Remote Desktop cannot connect: the network is not available.");
    notify(NoticeKind::Error, "Remote Desktop cannot connect because the network is not available. Check the network settings and try again.");
    return false;
  }
  if (program && !remote_app_desktop_) [[unlikely]] return false;   // (connect_program() said why)
  end_session();
  if (!last_computer_.assign(computer) || !last_user_.assign(user) || !host_text_.assign(host)) [[unlikely]] {
    say("Out of memory.");
    return false;
  }
  last_protocol_ = protocol;
  program_mode_ = program;
  exec_reported_ = false;
  if (program) {   // a new model for each connection: its windows and its Execute Result are this one's
    apps_ = UniquePointer<network::remote::rdp::RemoteApps>::make(allocator(), allocator());
    if (!apps_ || !apps_->set_program(last_program_.view(), last_folder_.view(), last_arguments_.view(), false)) [[unlikely]] {
      apps_ = UniquePointer<network::remote::rdp::RemoteApps>();
      program_mode_ = false;
      say("Out of memory.");
      return false;
    }
  }
  {
    kernel::ScopedMutex lock(question_mutex_);
    abandon_questions_ = false;
    question_ = Question::None;
    question_shown_ = false;
  }
  session_ = network::remote::make_session(allocator(), protocol, *environment_, *this);
  if (!session_) [[unlikely]] {
    say("Out of memory.");
    return false;
  }
  SessionSettings settings;
  settings.host = host;
  settings.port = port;
  settings.user = user;
  settings.view_only = view_only_;
  settings.clipboard = share_clipboard_;
  settings.sound = play_sound_;
  settings.microphone = use_microphone_;
  settings.share_desktop = share_desktop_;
  settings.printers = share_printers_;
  settings.smart_cards = share_smart_cards_;
  settings.ports = share_ports_;
  settings.print_prompts = &print_prompts_;
  // The desktop size asked of an RDP server: what the window shows without scrolling (whole multiples of 4 wide). A VNC server's desktop is
  // shared with whoever sits at it, so its size is left as it is (0).
  const bool rdp = protocol == Protocol::Rdp;
  settings.width = !rdp ? 0 : screen_.bounds().width > 200 ? static_cast<uint32_t>(screen_.bounds().width) & ~3u : 1024;
  settings.height = !rdp ? 0 : screen_.bounds().height > 200 ? static_cast<uint32_t>(screen_.bounds().height) : 768;
  if (program) {
    // The remote desktop is the desktop's window area, whose coordinates the program's windows then have; the desktop tells the server its work area.
    uint32_t width = 0, height = 0;
    remote_app_desktop_->remote_apps_area(&width, &height);
    settings.width = width >= 200 ? width & ~3u : 1024;
    settings.height = height >= 200 ? height : 768;
    settings.remote_apps = apps_.get();
    apps_->attach(session_.get(), &session_->framebuffer(), nullptr, nullptr);
    if (!remote_app_desktop_->show_remote_apps(*apps_)) {
      apps_->detach();
      session_ = UniquePointer<RemoteSession>();
      apps_ = UniquePointer<network::remote::rdp::RemoteApps>();
      program_mode_ = false;
      say("No more RemoteApp connections can be shown: end one of them first.");
      notify(NoticeKind::Error, "No more RemoteApp connections can be shown at the same time. End one of them first.");
      return false;
    }
    program_shown_ = true;
  }
  screen_.set_session(program ? nullptr : session_.get());   // (a program's picture is in its windows on the desktop)
  shown_state_ = SessionState::Idle;
  shown_generation_ = 0;
  was_connected_ = false;
  if (kernel::Clipboard* clipboard = clipboard_to_use()) clipboard_sequence_ = clipboard->sequence();
  if (!session_->start(settings)) {
    say("The connection could not be started: out of memory.");
    process_events();
    return false;
  }
  process_events();
  return true;
}

bool RemoteDesktop::connect_now() {
  const int32_t index = protocol_.selected_index();
  return connect(index == 1 ? Protocol::Vnc : Protocol::Rdp, computer_.text(), user_.text());
}

bool RemoteDesktop::reconnect() {
  if (last_computer_.empty()) return connect_now();
  String computer(allocator()), user(allocator());
  if (!computer.assign(last_computer_.view()) || !user.assign(last_user_.view())) [[unlikely]] return false;
  return connect(last_protocol_, computer.view(), user.view());
}

void RemoteDesktop::disconnect() {
  if (!session_) return;
  screen_.release_keys();
  {
    kernel::ScopedMutex lock(question_mutex_);
    abandon_questions_ = true;
  }
  session_->disconnect();
  process_events();
}

void RemoteDesktop::end_session() {
  if (!session_) return;
  screen_.release_keys();
  {
    kernel::ScopedMutex lock(question_mutex_);
    abandon_questions_ = true;
  }
  session_->disconnect();
  session_->wait();
  screen_.set_session(nullptr);
  // RemoteApp: the model lets go of the session before it goes; its windows leave the desktop.
  hide_program();
  if (apps_) apps_->detach();
  session_ = UniquePointer<RemoteSession>();
  apps_ = UniquePointer<network::remote::rdp::RemoteApps>();
  program_mode_ = false;
  if (credentials_.showing()) credentials_.close();
  if (identity_.showing()) identity_.close();
  // Easy Print's questions go with the session: one shown is withdrawn (its dialog closes, and its answer frees it).
  print_prompts_.clear();
  process_print_prompts();
}

void RemoteDesktop::close_now() { close(); }

bool RemoteDesktop::close_requested() {
  end_session();
  return true;
}

void RemoteDesktop::send_ctrl_alt_del() {
  if (session_) session_->send_ctrl_alt_del();
}

void RemoteDesktop::refresh_screen() {
  if (session_) session_->refresh();
}

void RemoteDesktop::toggle_clipboard() {
  share_clipboard_ = !share_clipboard_;
  say(share_clipboard_ ? StringView("Clipboard text is shared with the next connection.") : StringView("Clipboard text is not shared with the next connection."));
  update_commands();
}

void RemoteDesktop::toggle_sound() {
  play_sound_ = !play_sound_;
  say(play_sound_ ? StringView("The remote computer's sound plays here with the next connection.")
                  : StringView("The remote computer's sound does not play here with the next connection."));
  update_commands();
}

void RemoteDesktop::toggle_microphone() {
  use_microphone_ = !use_microphone_;
  say(use_microphone_ ? StringView("The remote computer may record from this microphone with the next connection.")
                      : StringView("The remote computer may not record from this microphone with the next connection."));
  update_commands();
}

void RemoteDesktop::toggle_desktop_folder() {
  share_desktop_ = !share_desktop_;
  say(share_desktop_ ? StringView("The Desktop folder is shared as a drive with the next connection: the remote computer can read and change its files.")
                     : StringView("The Desktop folder is not shared with the next connection."));
  update_commands();
}

void RemoteDesktop::toggle_printers() {
  share_printers_ = !share_printers_;
  say(share_printers_ ? StringView("This computer's printers are offered with the next connection.")
                      : StringView("This computer's printers are not offered with the next connection."));
  update_commands();
}

void RemoteDesktop::toggle_smart_cards() {
  share_smart_cards_ = !share_smart_cards_;
  say(share_smart_cards_ ? StringView("This computer's smart-card readers are offered with the next connection.")
                         : StringView("This computer's smart-card readers are not offered with the next connection."));
  update_commands();
}

void RemoteDesktop::toggle_ports() {
  share_ports_ = !share_ports_;
  say(share_ports_ ? StringView("This computer's serial and parallel ports are offered with the next connection.")
                   : StringView("This computer's serial and parallel ports are not offered with the next connection."));
  update_commands();
}

void RemoteDesktop::toggle_view_only() {
  view_only_ = !view_only_;
  say(view_only_ ? StringView("The next connection only shows the screen: no keys or mouse are sent.")
                 : StringView("The next connection sends the keys and the mouse."));
  update_commands();
}

void RemoteDesktop::release_keyboard() {
  screen_.release_keys();
  if (Window* w = window()) w->set_focus(&computer_);
  say("The keyboard is back with this computer. Click the remote screen to send keys to it again.");
}

void RemoteDesktop::focus_screen() {
  if (Window* w = window()) w->set_focus(&screen_);
}

// --- the view and the recent connections ------------------------------------------------------------------------------------------

void RemoteDesktop::set_scaled(bool scaled) {
  screen_.set_scaled(scaled);
  // Scroll bars only at the actual size (scaled, all of the remote screen is in view).
  hscroll_.set_visible(!scaled);
  vscroll_.set_visible(!scaled);
  layout();
}

void RemoteDesktop::show_actual_size() {
  const bool changed = screen_.scaled();
  set_scaled(false);
  update_commands();
  if (!changed) return;
  save_settings();
  say("The remote screen is shown at its actual size. Scroll to see the parts that do not fit.");
}

void RemoteDesktop::scale_to_window() {
  const bool changed = !screen_.scaled();
  set_scaled(true);
  update_commands();
  if (!changed) return;
  save_settings();
  say("The remote screen is scaled to fit the window.");
}

void RemoteDesktop::set_file_system(filesystem::IFileSystem* files) {
  files_ = files;
  load_settings();
  if (files_) set_scaled(settings_.scaled());   // (the view chosen last time)
  update_commands();
}

void RemoteDesktop::load_settings() {
  if (files_) (void)settings_.load(*files_);   // (none, or not readable: no recent connections)
}

void RemoteDesktop::save_settings() {
  settings_.set_scaled(screen_.scaled());
  if (files_) (void)settings_.save(*files_);   // (not writable: they last as long as the window)
}

void RemoteDesktop::menus_opening() {
  load_settings();   // (another Remote Desktop window may have connected somewhere meanwhile)
  rebuild_recent_items();
  update_commands();
}

void RemoteDesktop::rebuild_recent_items() {
  Menu* file = menu_.menu(0);
  if (!file || !recent_separator_) return;
  for (uint32_t i = 0; i < recent_shown_; ++i) {
    if (recent_items_[i]) (void)file->remove_item(recent_items_[i]);
    recent_items_[i] = nullptr;
  }
  recent_shown_ = 0;
  const int32_t separator = file->index_of(recent_separator_);
  if (separator < 0) [[unlikely]] return;
  // "1 computer (VNC, user)": numbered from 1, the number's last digit the access key (the tenth is 10, with 0).
  String text(allocator());
  for (uint32_t i = 0; i < settings_.recent_count() && i < RemoteDesktopSettings::kMaxRecent; ++i) {
    const RemoteRecent* recent = settings_.recent(i);
    if (!recent) break;
    // ("1 ||notepad on computer (RDP, user)" for a RemoteApp program)
    const bool ok = text.assign("") && text.append_uint(i + 1) && text.append(" ") &&
                    (recent->program.empty() || (text.append(recent->program.view()) && text.append(" on "))) && text.append(recent->computer.view()) && text.append(" (") &&
                    text.append(network::remote::protocol_name(recent->protocol)) && (recent->user.empty() || (text.append(", ") && text.append(recent->user.view()))) &&
                    text.append(")");
    if (!ok) [[unlikely]] break;
    MenuItem* item = file->insert_item(static_cast<uint32_t>(separator) + 1 + i, text.view(), {&RemoteDesktop::on_recent, &recent_slots_[i]});
    if (!item) [[unlikely]] break;
    item->access_key = static_cast<char>('0' + (i + 1) % 10);
    recent_items_[i] = item;
    recent_shown_ = i + 1;
  }
}

void RemoteDesktop::on_recent(void* slot, Control&) {
  const RecentSlot* s = static_cast<const RecentSlot*>(slot);
  (void)s->owner->connect_recent(s->index);
}

bool RemoteDesktop::connect_recent(uint32_t index) {
  const RemoteRecent* recent = settings_.recent(index);
  if (!recent) return false;
  String computer(allocator()), user(allocator()), program(allocator()), arguments(allocator());
  if (!computer.assign(recent->computer.view()) || !user.assign(recent->user.view()) || !program.assign(recent->program.view()) ||
      !arguments.assign(recent->arguments.view())) [[unlikely]]
    return false;
  const Protocol protocol = recent->protocol;
  if (!program.empty()) {   // a RemoteApp program: started again (in the folder it was given last, if it is the same program)
    protocol_.set_selected_index(0);
    computer_.set_text(computer.view());
    user_.set_text(user.view());
    if (!last_program_.view().equals_ignore_case(program.view())) last_folder_.clear();
    return connect_program(computer.view(), user.view(), program.view(), arguments.view(), last_folder_.view());
  }
  // The row shows where it goes, as if it had been typed there.
  protocol_.set_selected_index(protocol == Protocol::Vnc ? 1 : 0);
  computer_.set_text(computer.view());
  user_.set_text(user.view());
  return connect(protocol, computer.view(), user.view());
}

void RemoteDesktop::remember_connection() {
  StringView computer = last_computer_.view();
  while (!computer.empty() && computer[0] == ' ') computer = computer.substr(1);
  while (!computer.empty() && computer[computer.size() - 1] == ' ') computer = computer.first(computer.size() - 1);
  load_settings();   // (what another window saved meanwhile stays)
  const bool ok = program_mode_ ? settings_.add_recent(last_protocol_, computer, last_user_.view(), last_program_.view(), last_arguments_.view())
                                : settings_.add_recent(last_protocol_, computer, last_user_.view());
  if (!ok) return;   // (a name that cannot be kept: not remembered)
  save_settings();
}

void RemoteDesktop::clear_recent() {
  WindowManager* wm = manager();
  if (settings_.recent_count() == 0 || !wm || clear_question_.showing()) return;
  // Not undoable, so asked; the default (Enter) keeps the list.
  clear_question_.set_texts("Remote Desktop", "Clear the list of recent connections?", "The computers are taken off the File menu. This cannot be undone.",
                            "Clear", "Cancel");
  clear_question_.set_default_choice(MessageDialog::Choice::Decline);
  clear_question_.on_result({&RemoteDesktop::on_clear_answered, this});
  (void)clear_question_.show(*wm);
}

void RemoteDesktop::on_clear_answered(void* self, Control&) {
  auto* d = static_cast<RemoteDesktop*>(self);
  if (d->clear_question_.accepted()) d->clear_recent_now();
}

void RemoteDesktop::clear_recent_now() {
  load_settings();
  settings_.clear_recent();
  save_settings();
  rebuild_recent_items();
  update_commands();
  say("The list of recent connections was cleared.");
}

bool RemoteDesktop::window_shortcut(const KeyArgs& args) {
  if (!(args.modifiers & kCtrl) || !(args.modifiers & kAlt) || (args.modifiers & hardware::modifier::kShift)) return false;
  if (args.usage == hardware::key::kPageUp) {
    show_actual_size();
    return true;
  }
  if (args.usage == hardware::key::kPageDown) {
    scale_to_window();
    return true;
  }
  return false;
}

bool RemoteDesktop::on_key(const KeyArgs& args) {
  if (window_shortcut(args)) return true;
  if (args.usage == hardware::key::kEnter && !args.modifiers) {
    Window* w = window();
    Control* focus = w ? w->focus() : nullptr;
    if (focus == &computer_ || focus == &user_ || focus == &protocol_) {
      (void)connect_now();   // (handled either way: a failure says why itself)
      return true;
    }
  }
  return Frame::on_key(args);
}

void RemoteDesktop::layout() {
  Frame::layout();
  update_scroll();
  follow_view_size();
}

void RemoteDesktop::follow_view_size() {
  // The remote desktop follows the view's size, where the server can change it (an RDP server with display control); the session waits
  // for the size to settle before it asks the server.
  if (!session_ || !session_->can_resize() || program_mode_) {   // (a RemoteApp program's desktop is the desktop's area, which the desktop keeps)
    asked_width_ = asked_height_ = 0;
    return;
  }
  const Rect2D view = screen_.bounds();
  if (view.width < 200 || view.height < 200) return;
  const uint32_t width = static_cast<uint32_t>(view.width) & ~1u, height = static_cast<uint32_t>(view.height);
  if (width == asked_width_ && height == asked_height_) return;
  if (session_->request_size(width, height)) {
    asked_width_ = width;
    asked_height_ = height;
  }
}

void RemoteDesktop::update_scroll() {
  uint32_t width = 0, height = 0;
  if (session_) {
    network::remote::RemoteFramebuffer& fb = session_->framebuffer();
    kernel::ScopedMutex lock(fb.mutex());
    width = fb.width();
    height = fb.height();
  }
  const Rect2D view = screen_.bounds();
  hscroll_.set_metrics(static_cast<int32_t>(width), static_cast<int32_t>(view.width));
  vscroll_.set_metrics(static_cast<int32_t>(height), static_cast<int32_t>(view.height));
  screen_.set_scroll(hscroll_.value(), vscroll_.value());
}

void RemoteDesktop::update_commands() {
  const bool live = session_ && session_->state() != SessionState::Disconnected;
  const bool running = session_ && session_->state() == SessionState::Connected;
  const bool input = running && !session_->view_only();
  connect_.set_enabled(true);
  disconnect_.set_enabled(live);
  if (connect_item_) connect_item_->set_enabled(true);
  if (disconnect_item_) disconnect_item_->set_enabled(live);
  if (reconnect_item_) reconnect_item_->set_enabled(!last_computer_.empty());
  if (clipboard_item_) clipboard_item_->set_checked(share_clipboard_);
  if (view_only_item_) view_only_item_->set_checked(view_only_);
  if (sound_item_) sound_item_->set_checked(play_sound_);
  if (microphone_item_) microphone_item_->set_checked(use_microphone_);
  if (desktop_item_) desktop_item_->set_checked(share_desktop_);
  if (printers_item_) printers_item_->set_checked(share_printers_);
  if (smart_cards_item_) smart_cards_item_->set_checked(share_smart_cards_);
  if (ports_item_) ports_item_->set_checked(share_ports_);
  if (refresh_item_) refresh_item_->set_enabled(running);
  if (actual_size_item_) actual_size_item_->set_checked(!screen_.scaled());
  if (scale_item_) scale_item_->set_checked(screen_.scaled());
  if (clear_recent_item_) clear_recent_item_->set_enabled(settings_.recent_count() > 0);
  if (program_item_) program_item_->set_enabled(remote_app_desktop_ != nullptr);   // (only where a desktop takes the program's windows)
  // (a RemoteApp program's keyboard goes with its windows on the desktop: the window's screen has none to take or give back)
  if (focus_item_) focus_item_->set_enabled(running && !program_mode_);
  if (cad_item_) cad_item_->set_enabled(input);
  if (release_item_) release_item_->set_enabled(input && !program_mode_);
}

// --- what the session reports -----------------------------------------------------------------------------------------------------

void RemoteDesktop::session_changed() {
  __atomic_store_n(&events_, true, __ATOMIC_SEQ_CST);
  wake();
}

void RemoteDesktop::wake() {
  if (!__atomic_load_n(&events_, __ATOMIC_SEQ_CST)) return;
  if (__atomic_exchange_n(&dispatched_, true, __ATOMIC_SEQ_CST)) return;
  Window* win = window();
  // Not on the screen, or a window without handler threads (where dispatch() would run the handler here, on the session's thread): tick()
  // and manager_changed() look at the events on the interface's thread instead.
  if (!win || !win->has_handler_thread()) {
    __atomic_store_n(&dispatched_, false, __ATOMIC_SEQ_CST);
    return;
  }
  win->dispatch({&RemoteDesktop::on_events, this}, *this);
}

void RemoteDesktop::manager_changed() {
  Frame::manager_changed();
  if (manager()) wake();
}

void RemoteDesktop::on_events(void* self, Control&) {
  auto* d = static_cast<RemoteDesktop*>(self);
  __atomic_store_n(&d->dispatched_, false, __ATOMIC_SEQ_CST);
  d->process_events();
}

void RemoteDesktop::ring_bell() {
  // (No sound device is reachable from here: the bell shows in the status bar, which is what the guidelines ask for anyway - no meaning by
  // sound alone.)
  say("The remote computer rang its bell.");
}

void RemoteDesktop::process_events() {
  __atomic_store_n(&events_, false, __ATOMIC_SEQ_CST);
  if (!session_) {
    process_print_prompts();   // (a session that ended withdrew its questions: their dialog closes)
    update_commands();
    return;
  }
  RemoteSession& s = *session_;
  // The picture: a new size resets the scroll bars; damage is painted.
  {
    network::remote::RemoteFramebuffer& fb = s.framebuffer();
    bool resized = false, damaged = false;
    graphics::Rect2D damage;
    {
      kernel::ScopedMutex lock(fb.mutex());
      resized = fb.generation() != shown_generation_;
      shown_generation_ = fb.generation();
      damaged = fb.take_damage(&damage);
    }
    if (damaged && program_mode_ && apps_) {   // RemoteApp: the windows under the damage are painted again
      const int32_t right = damage.x + static_cast<int32_t>(damage.width), bottom = damage.y + static_cast<int32_t>(damage.height);
      apps_->framebuffer_damage(network::remote::rdp::rail::Rect{damage.x, damage.y, right, bottom});
      damaged = false;
    }
    if (damaged) screen_.add_damage(damage);   // (scaled, only that part is scaled again)
    if (resized) {
      hscroll_.set_value(0);
      vscroll_.set_value(0);
      update_scroll();
    }
    if (resized || damaged) screen_.invalidate();
  }
  screen_.update_cursor();
  // The clipboard and the bell.
  String text(allocator());
  if (s.take_clipboard(&text)) {
    if (kernel::Clipboard* clipboard = clipboard_to_use()) {
      if (!text.empty() && clipboard->set_text(text.view())) clipboard_sequence_ = clipboard->sequence();
    }
  }
  if (s.take_bell()) ring_bell();
  update_status();
  process_program();
  show_question();
  process_print_prompts();
  update_commands();
}

void RemoteDesktop::process_program() {
  if (!program_mode_ || !apps_ || !session_) return;
  if (session_->state() == SessionState::Disconnected) {   // its windows go with the connection
    hide_program();
    return;
  }
  network::remote::rdp::RemoteExecResult result;
  String exe(allocator());
  if (exec_reported_ || !apps_->exec_answered(&result, &exe)) return;
  exec_reported_ = true;
  if (result.result == network::remote::rdp::rail::kExecOk) return;
  // The program could not be started: said, and the connection (which shows nothing without it) ended.
  String text(allocator());
  if (text.assign(last_program_.view()) && text.append(" could not be started on ") && text.append(host_text_.view()) && text.append(": ") &&
      text.append(network::remote::rdp::rail::exec_result_text(result.result))) {
    say(text.view());
    notify(NoticeKind::Error, text.view());
  }
  hide_program();
  {
    kernel::ScopedMutex lock(question_mutex_);
    abandon_questions_ = true;
  }
  session_->disconnect();
}

void RemoteDesktop::hide_program() {
  if (!program_shown_) return;
  program_shown_ = false;
  if (apps_ && remote_app_desktop_) remote_app_desktop_->hide_remote_apps(*apps_);
}

void RemoteDesktop::update_status() {
  if (!session_) return;
  RemoteSession& s = *session_;
  const SessionState state = s.state();
  const bool changed = state != shown_state_;
  shown_state_ = state;
  String text(allocator());
  String detail(allocator()), security(allocator());
  (void)s.copy_detail(&detail);
  (void)s.copy_security(&security);
  bool ok = true;
  switch (state) {
    case SessionState::Idle:
    case SessionState::Connecting: ok = text.assign("Connecting to ") && text.append(host_text_.view()) && text.append("..."); break;
    case SessionState::Securing: ok = text.assign("Checking the identity of ") && text.append(host_text_.view()) && text.append("..."); break;
    case SessionState::Authenticating: ok = text.assign("Signing in to ") && text.append(host_text_.view()) && text.append("..."); break;
    case SessionState::Starting: ok = text.assign("Starting the session on ") && text.append(host_text_.view()) && text.append("..."); break;
    case SessionState::Reconnecting: ok = text.assign("The connection to ") && text.append(host_text_.view()) && text.append(" was lost. Reconnecting..."); break;
    case SessionState::Connected:
      was_connected_ = true;
      ok = program_mode_ ? text.assign("Running ") && text.append(last_program_.view()) && text.append(" on ") && text.append(host_text_.view()) &&
                               text.append(". Its windows are on the desktop.")
                         : text.assign("Connected to ") && text.append(host_text_.view()) && text.append(s.view_only() ? ", view only." : ".");
      break;
    case SessionState::Disconnected: {
      const SessionError error = s.error();
      if (error == SessionError::None) {
        ok = text.assign("The session with ") && text.append(host_text_.view()) && text.append(" ended.");
      } else if (error == SessionError::Cancelled) {
        ok = text.assign("Disconnected from ") && text.append(host_text_.view()) && text.append(".");
      } else {
        ok = text.assign(was_connected_ ? "The connection to " : "Could not connect to ") && text.append(host_text_.view()) &&
             text.append(was_connected_ ? " was lost: " : ": ") &&
             text.append(network::remote::session_error_text(error));
      }
      if (ok && !detail.empty()) ok = text.append(" ") && text.append(detail.view());
      break;
    }
  }
  if (!ok) return;
  if (changed || state == SessionState::Disconnected) say(text.view());
  if (changed) {
    // The message on the screen while there is no picture, and the title: the computer the window shows.
    screen_.set_message(state == SessionState::Connected && !program_mode_ ? StringView() : text.view());
    if (title_text_.assign(host_text_.view()) && title_text_.append(" - Remote Desktop")) set_title(title_text_.view());
    if (state == SessionState::Connected && changed) {
      // The keyboard goes to the remote computer, which is told this keyboard's lock keys (by the focus coming, or here if it was there).
      // (A RemoteApp program's windows take the keyboard as the desktop's frames do; the window's screen shows nothing then.)
      const Window* w = window();
      const bool had_focus = w && w->focus() == &screen_;
      if (!program_mode_) focus_screen();
      if (had_focus && !program_mode_) screen_.send_lock_keys();
      update_scroll();
      remember_connection();
    }
    if (state == SessionState::Disconnected) {
      const SessionError error = s.error();
      // (Not when the user said no to a question: they know.)
      const bool answered_no = error == SessionError::NoCredentials || error == SessionError::IdentityRejected;
      if (error != SessionError::None && error != SessionError::Cancelled && !answered_no) notify(NoticeKind::Error, text.view());
      screen_.release_keys();
      if (Window* w = window()) {
        if (w->focus() == &screen_) w->set_focus(&computer_);
      }
    }
  }
  String sec(allocator());
  if (!security.empty()) (void)(sec.assign("Security: ") && sec.append(security.view()));
  else if (state == SessionState::Connected) (void)sec.assign("Security: none (not encrypted)");
  security_.set_text(sec.view());
}

// --- the questions the session asks --------------------------------------------------------------------------------------------------

bool RemoteDesktop::ask_credentials(CredentialFields fields, bool failed, Credentials* credentials) {
  {
    kernel::ScopedMutex lock(question_mutex_);
    if (abandon_questions_ || question_ != Question::None) return false;
    question_ = Question::Credentials;
    answer_ = Answer::Waiting;
    question_shown_ = false;
    question_fields_ = fields;
    question_failed_ = failed;
    String user(allocator());
    bool ok = credentials->domain.empty() || (user.assign(credentials->domain.view()) && user.append("\\"));
    ok = ok && user.append(credentials->user.view()) && question_user_.assign(user.view());
    if (!ok) [[unlikely]] {
      question_ = Question::None;
      return false;
    }
  }
  session_changed();
  for (;;) {   // (the session's thread waits; the interface's thread shows the dialog)
    kernel::sleep_us(20000);
    kernel::ScopedMutex lock(question_mutex_);
    if (abandon_questions_) {
      question_ = Question::None;
      answer_password_.wipe();
      return false;
    }
    if (answer_ == Answer::Waiting) continue;
    const bool yes = answer_ == Answer::Yes;
    question_ = Question::None;
    if (yes) {
      // "DOMAIN\user" is passed whole for RDP, which splits it; VNC has only a password.
      credentials->domain.clear();
      if (!credentials->user.assign(answer_user_.view()) || !credentials->password.assign(answer_password_.view())) [[unlikely]] {
        answer_password_.wipe();
        return false;
      }
    }
    answer_password_.wipe();
    return yes;
  }
}

bool RemoteDesktop::ask_identity(const IdentityQuestion& question) {
  {
    kernel::ScopedMutex lock(question_mutex_);
    if (abandon_questions_ || question_ != Question::None) return false;
    question_ = Question::Identity;
    answer_ = Answer::Waiting;
    question_shown_ = false;
    question_changed_ = question.changed;
    question_key_only_ = question.key_only;
    for (int i = 0; i < 32; ++i) question_fingerprint_[i] = question.fingerprint[i];
    if (!question_user_.assign(question.host)) [[unlikely]] {
      question_ = Question::None;
      return false;
    }
  }
  session_changed();
  for (;;) {
    kernel::sleep_us(20000);
    kernel::ScopedMutex lock(question_mutex_);
    if (abandon_questions_) {
      question_ = Question::None;
      return false;
    }
    if (answer_ == Answer::Waiting) continue;
    const bool yes = answer_ == Answer::Yes;
    question_ = Question::None;
    return yes;
  }
}

bool RemoteDesktop::ask_new_password(const PasswordChangeQuestion& question, String* new_password) {
  {
    kernel::ScopedMutex lock(question_mutex_);
    if (abandon_questions_ || question_ != Question::None) return false;
    question_ = Question::NewPassword;
    answer_ = Answer::Waiting;
    question_shown_ = false;
    String user(allocator());
    bool ok = question.domain.empty() || (user.assign(question.domain) && user.append("\\"));
    ok = ok && user.append(question.user) && question_user_.assign(user.view()) && question_note_.assign(question.refusal);
    if (!ok) [[unlikely]] {
      question_ = Question::None;
      return false;
    }
  }
  session_changed();
  for (;;) {   // (as ask_credentials)
    kernel::sleep_us(20000);
    kernel::ScopedMutex lock(question_mutex_);
    if (abandon_questions_ || answer_ != Answer::Waiting) {
      const bool yes = !abandon_questions_ && answer_ == Answer::Yes && new_password->assign(answer_password_.view());
      question_ = Question::None;
      answer_password_.wipe();
      return yes;
    }
  }
}

void RemoteDesktop::on_print_prompts(void* self) { static_cast<RemoteDesktop*>(self)->session_changed(); }

void RemoteDesktop::process_print_prompts() {
  if (print_dialog_.showing()) {
    bool withdrawn = false, moved = false;
    int32_t x = 0, y = 0;
    if (!print_prompts_.take_change(print_dialog_.prompt_id(), &withdrawn, &moved, &x, &y)) return;
    if (withdrawn) {
      print_dialog_.close();   // (on_print_dialog_done answers it, which the session no longer waits for)
      return;
    }
    if (moved) print_dialog_.move_to(x, y);
    return;
  }
  WindowManager* wm = manager();
  if (!wm) return;   // (shown once the window is on the screen)
  network::remote::PrintPrompts::Prompt prompt;
  if (!print_prompts_.take_shown(&prompt)) return;
  if (!print_dialog_.show(*wm, prompt, host_text_.view(), {&RemoteDesktop::on_print_dialog_done, this})) [[unlikely]]
    print_prompts_.answer(prompt.id, false, prompt.settings);
}

void RemoteDesktop::on_print_dialog_done(void* self, Control&) {
  auto* d = static_cast<RemoteDesktop*>(self);
  d->print_prompts_.answer(d->print_dialog_.prompt_id(), d->print_dialog_.accepted(), d->print_dialog_.settings());
  d->process_print_prompts();   // the next question, if one waits
}

void RemoteDesktop::show_question() {
  WindowManager* wm = manager();
  kernel::ScopedMutex lock(question_mutex_);
  if (question_ == Question::None || question_shown_) return;
  if (!wm) {   // (not on the screen: nobody can answer)
    answer_ = Answer::No;
    return;
  }
  question_shown_ = true;
  if (question_ == Question::Credentials) {
    const StringView note = question_failed_ ? StringView("The user name or password was not accepted. Try again.")
                            : question_fields_ == CredentialFields::Password ? StringView("The computer asks for its password.")
                                                                             : StringView("Type the user name (DOMAIN\\name for a domain account) and the password.");
    const CredentialsDialog::Style style = question_fields_ == CredentialFields::Password ? CredentialsDialog::Style::PasswordOnly : CredentialsDialog::Style::Login;
    if (!credentials_.show(*wm, host_text_.view(), note, question_user_.view(), {&RemoteDesktop::on_credentials_done, this}, style)) answer_ = Answer::No;
  } else if (question_ == Question::NewPassword) {
    if (!credentials_.show(*wm, host_text_.view(), question_note_.view(), question_user_.view(), {&RemoteDesktop::on_credentials_done, this},
                           CredentialsDialog::Style::NewPassword))
      answer_ = Answer::No;
  } else {
    if (!identity_.show(*wm, host_text_.view(), question_fingerprint_, question_key_only_, question_changed_, {&RemoteDesktop::on_identity_done, this})) answer_ = Answer::No;
  }
}

void RemoteDesktop::on_credentials_done(void* self, Control&) {
  auto* d = static_cast<RemoteDesktop*>(self);
  {
    kernel::ScopedMutex lock(d->question_mutex_);
    const bool yes = d->credentials_.accepted();
    if (d->question_ == Question::NewPassword) {   // (the account stays; only the new password is the answer)
      d->answer_ = yes && d->answer_password_.assign(d->credentials_.new_password()) ? Answer::Yes : Answer::No;
    } else if (yes && (!d->answer_user_.assign(d->credentials_.user()) || !d->answer_password_.assign(d->credentials_.password()))) [[unlikely]] {
      d->answer_ = Answer::No;
    } else {
      d->answer_ = yes ? Answer::Yes : Answer::No;
    }
    if (yes && d->question_ == Question::Credentials && !d->answer_user_.empty() && d->last_user_.assign(d->answer_user_.view()))
      d->user_.set_text(d->answer_user_.view());
  }
  d->credentials_.clear();
}

void RemoteDesktop::on_identity_done(void* self, Control&) {
  auto* d = static_cast<RemoteDesktop*>(self);
  kernel::ScopedMutex lock(d->question_mutex_);
  d->answer_ = d->identity_.accepted() ? Answer::Yes : Answer::No;
}

// --- this computer's clipboard -------------------------------------------------------------------------------------------------------

void RemoteDesktop::tick() {
  if (__atomic_load_n(&events_, __ATOMIC_SEQ_CST) && !__atomic_load_n(&dispatched_, __ATOMIC_SEQ_CST)) process_events();   // (see wake())
  follow_view_size();   // (display control may have opened since the last layout)
  if (!session_ || !share_clipboard_ || session_->state() != SessionState::Connected || session_->view_only()) return;
  kernel::Clipboard* clipboard = clipboard_to_use();
  if (!clipboard) return;
  const uint64_t sequence = clipboard->sequence();
  if (sequence == clipboard_sequence_) return;
  clipboard_sequence_ = sequence;
  String text(allocator());
  if (clipboard->has_text() && clipboard->get_text(&text)) session_->set_clipboard(text.view());
}

void RemoteScreenView::describe(gui::ControlDescription* out) const {
  out->is("screen of another computer");
}

}  // namespace desktop
