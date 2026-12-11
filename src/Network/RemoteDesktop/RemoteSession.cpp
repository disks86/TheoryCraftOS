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

#include "Network/RemoteDesktop/RemoteSession.hpp"
#include "Crypto/Crypto.hpp"
#include "Kernel/Thread.hpp"
#include "Network/Dns/IDnsResolver.hpp"
#include "Network/Tls/TlsSocket.hpp"

namespace network::remote {

namespace {

const char* tls_error_detail(const TlsSocket& tls) {
  switch (tls.error()) {
    case TlsError::None: return "";
    case TlsError::Transport: return "the connection closed during the TLS handshake";
    case TlsError::Timeout: return "the TLS handshake took too long";
    case TlsError::Protocol: return "the computer sent something that is not valid TLS";
    case TlsError::Alert: return "the computer ended the TLS handshake with an alert";
    case TlsError::BadRecord: return "a TLS record failed its check";
    case TlsError::Certificate: return "the computer's certificate could not be used";
    case TlsError::Unsupported: return "no TLS version or cipher suite in common";
    case TlsError::Internal: return "out of memory during the TLS handshake";
    case TlsError::Truncated: return "the TLS connection was cut short";
  }
  return "";
}

}  // namespace

const char* protocol_name(Protocol protocol) { return protocol == Protocol::Rdp ? "RDP" : "VNC"; }

uint16_t default_port(Protocol protocol) { return protocol == Protocol::Rdp ? kRdpPort : kVncPort; }

const char* session_error_text(SessionError error) {
  switch (error) {
    case SessionError::None: return "The remote session ended.";
    case SessionError::Unreachable: return "The computer could not be reached. Check its name and that it accepts remote connections.";
    case SessionError::ConnectionLost: return "The connection to the computer was lost.";
    case SessionError::ServerClosed: return "The computer closed the connection.";
    case SessionError::Protocol: return "The computer sent something this program does not understand.";
    case SessionError::Unsupported: return "The computer asks for something this program cannot do.";
    case SessionError::AuthenticationFailed: return "The user name or password was not accepted.";
    case SessionError::NoCredentials: return "The computer needs a user name or password.";
    case SessionError::IdentityRejected: return "The computer's identity was not accepted.";
    case SessionError::Tls: return "A secure connection to the computer could not be made.";
    case SessionError::Licensing: return "The computer needs a client licence that could not be obtained.";
    case SessionError::ServerDenied: return "The computer refused the session.";
    case SessionError::Cancelled: return "The session was disconnected.";
    case SessionError::OutOfMemory: return "There was not enough memory for the session.";
  }
  return "The remote session ended.";
}

// --- RemoteFramebuffer ---------------------------------------------------------------------------------------------------------------

graphics::Surface RemoteFramebuffer::surface() {
  graphics::Surface s;
  s.pixels = pixels_.view();
  s.width = width_;
  s.height = height_;
  s.pitch = width_;
  s.format = graphics::Format::B8G8R8A8Unorm;
  return s;
}

bool RemoteFramebuffer::resize(uint32_t width, uint32_t height) {
  const uint64_t count = uint64_t{width} * height;
  ++generation_;
  if (count > (uint64_t{1} << 28)) [[unlikely]] {   // (16384 x 16384: larger than any protocol allows)
    width_ = height_ = 0;
    damage_left_ = damage_right_ = 0;
    return false;
  }
  pixels_.clear();
  if (!pixels_.resize(count)) [[unlikely]] {
    width_ = height_ = 0;
    damage_left_ = damage_right_ = 0;
    return false;
  }
  pixels_.view().fill(0xFF000000u);
  width_ = width;
  height_ = height;
  damage_left_ = damage_top_ = 0;
  damage_right_ = static_cast<int32_t>(width);
  damage_bottom_ = static_cast<int32_t>(height);
  if (width == 0 || height == 0) damage_left_ = damage_right_ = 0;
  return true;
}

ArrayView<uint32_t> RemoteFramebuffer::span(uint32_t x, uint32_t y, uint32_t width) {
  if (y >= height_ || x > width_ || width > width_ - x) [[unlikely]] return ArrayView<uint32_t>();
  return pixels_.view().subview(uint64_t{y} * width_ + x, width);
}

ArrayView<const uint32_t> RemoteFramebuffer::span(uint32_t x, uint32_t y, uint32_t width) const {
  if (y >= height_ || x > width_ || width > width_ - x) [[unlikely]] return ArrayView<const uint32_t>();
  return pixels_.view().subview(uint64_t{y} * width_ + x, width);
}

bool RemoteFramebuffer::clip(int32_t* x, int32_t* y, uint32_t* width, uint32_t* height) const {
  int64_t left = *x, top = *y, right = left + *width, bottom = top + *height;
  left = left < 0 ? 0 : left;
  top = top < 0 ? 0 : top;
  right = right > width_ ? width_ : right;
  bottom = bottom > height_ ? height_ : bottom;
  if (left >= right || top >= bottom) return false;
  *x = static_cast<int32_t>(left);
  *y = static_cast<int32_t>(top);
  *width = static_cast<uint32_t>(right - left);
  *height = static_cast<uint32_t>(bottom - top);
  return true;
}

void RemoteFramebuffer::damage(int32_t x, int32_t y, uint32_t width, uint32_t height) {
  if (!clip(&x, &y, &width, &height)) return;
  const int32_t right = x + static_cast<int32_t>(width), bottom = y + static_cast<int32_t>(height);
  if (damage_left_ == damage_right_) {
    damage_left_ = x;
    damage_top_ = y;
    damage_right_ = right;
    damage_bottom_ = bottom;
    return;
  }
  damage_left_ = x < damage_left_ ? x : damage_left_;
  damage_top_ = y < damage_top_ ? y : damage_top_;
  damage_right_ = right > damage_right_ ? right : damage_right_;
  damage_bottom_ = bottom > damage_bottom_ ? bottom : damage_bottom_;
}

bool RemoteFramebuffer::take_damage(graphics::Rect2D* out) {
  if (damage_left_ == damage_right_) return false;
  out->x = damage_left_;
  out->y = damage_top_;
  out->width = static_cast<uint32_t>(damage_right_ - damage_left_);
  out->height = static_cast<uint32_t>(damage_bottom_ - damage_top_);
  damage_left_ = damage_right_ = 0;
  return true;
}

void RemoteFramebuffer::fill(int32_t x, int32_t y, uint32_t width, uint32_t height, uint32_t color) {
  if (!clip(&x, &y, &width, &height)) return;
  for (uint32_t row = 0; row < height; ++row) span(static_cast<uint32_t>(x), static_cast<uint32_t>(y) + row, width).fill(color);
  damage(x, y, width, height);
}

bool RemoteFramebuffer::put(int32_t x, int32_t y, uint32_t width, uint32_t height, ArrayView<const uint32_t> source, uint32_t pitch) {
  if (height == 0 || width == 0) return true;
  if (pitch < width || uint64_t{pitch} * (height - 1) + width > source.size()) [[unlikely]] return false;
  int32_t cx = x, cy = y;
  uint32_t cw = width, ch = height;
  if (!clip(&cx, &cy, &cw, &ch)) return true;
  const uint32_t skip_x = static_cast<uint32_t>(cx - x), skip_y = static_cast<uint32_t>(cy - y);
  for (uint32_t row = 0; row < ch; ++row)
    (void)span(static_cast<uint32_t>(cx), static_cast<uint32_t>(cy) + row, cw).copy_from(source.subview(uint64_t{skip_y + row} * pitch + skip_x, cw));
  damage(cx, cy, cw, ch);
  return true;
}

void RemoteFramebuffer::copy(int32_t source_x, int32_t source_y, uint32_t width, uint32_t height, int32_t x, int32_t y) {
  // Clip the source and the target together: what is outside either is not copied.
  int64_t sx = source_x, sy = source_y, dx = x, dy = y, w = width, h = height;
  if (sx < 0) { dx -= sx; w += sx; sx = 0; }
  if (sy < 0) { dy -= sy; h += sy; sy = 0; }
  if (dx < 0) { sx -= dx; w += dx; dx = 0; }
  if (dy < 0) { sy -= dy; h += dy; dy = 0; }
  if (sx + w > width_) w = width_ - sx;
  if (dx + w > width_) w = width_ - dx;
  if (sy + h > height_) h = height_ - sy;
  if (dy + h > height_) h = height_ - dy;
  if (w <= 0 || h <= 0) return;
  const uint32_t cw = static_cast<uint32_t>(w), ch = static_cast<uint32_t>(h);
  // Rows go top to bottom when the target is above the source, else bottom to top, so that no row is overwritten before it is read; within
  // a row copy_from moves the pixels as memmove does.
  const bool upward = dy <= sy;
  for (uint32_t i = 0; i < ch; ++i) {
    const uint32_t row = upward ? i : ch - 1 - i;
    (void)span(static_cast<uint32_t>(dx), static_cast<uint32_t>(dy) + row, cw).copy_from(ArrayView<const uint32_t>(span(static_cast<uint32_t>(sx), static_cast<uint32_t>(sy) + row, cw)));
  }
  damage(static_cast<int32_t>(dx), static_cast<int32_t>(dy), cw, ch);
}

// --- RemoteSession -------------------------------------------------------------------------------------------------------------------

RemoteSession::RemoteSession(allocators::IAllocator& allocator, Protocol protocol, const SessionEnvironment& environment, ISessionHost& host)
    : allocator_(allocator),
      protocol_(protocol),
      env_(environment),
      host_iface_(host),
      host_(allocator),
      user_(allocator),
      domain_(allocator),
      password_(allocator),
      client_name_(allocator),
      target_host_(allocator),
      accepted_(allocator),
      credentials_(allocator),
      framebuffer_(allocator),
      detail_(allocator),
      title_(allocator),
      security_(allocator),
      cursor_(allocator),
      clipboard_in_(allocator),
      clipboard_out_(allocator),
      input_(allocator) {}

RemoteSession::~RemoteSession() {
  disconnect();
  wait();
  credentials_.wipe();
  password_.wipe();
}

bool RemoteSession::copy_settings(const SessionSettings& settings) {
  if (settings.host.empty()) [[unlikely]] return false;
  settings_ = settings;
  if (!host_.assign(settings.host) || !user_.assign(settings.user) || !domain_.assign(settings.domain) || !password_.assign(settings.password) ||
      !client_name_.assign(settings.client_name.empty() ? StringView("TheoryCraftOS") : settings.client_name)) [[unlikely]]
    return false;
  settings_.host = host_.view();
  settings_.user = user_.view();
  settings_.domain = domain_.view();
  settings_.password = password_.view();
  settings_.client_name = client_name_.view();
  if (!credentials_.user.assign(user_.view()) || !credentials_.domain.assign(domain_.view()) || !credentials_.password.assign(password_.view())) [[unlikely]]
    return false;
  port_ = settings.port ? settings.port : default_port(protocol_);
  view_only_ = settings.view_only;
  return true;
}

bool RemoteSession::start(const SessionSettings& settings) {
  {
    kernel::ScopedMutex lock(mutex_);
    if (started_) [[unlikely]] return false;
    started_ = true;
  }
  if (!copy_settings(settings)) [[unlikely]] {
    fail(SessionError::OutOfMemory);
    set_state(SessionState::Disconnected);
    return false;
  }
  set_state(SessionState::Connecting);
  thread_ = kernel::spawn(&RemoteSession::thread_main, this, "remote-session");
  if (!thread_) [[unlikely]] {
    fail(SessionError::OutOfMemory);
    set_state(SessionState::Disconnected);
    return false;
  }
  return true;
}

void RemoteSession::thread_main(void* self) {
  RemoteSession* session = static_cast<RemoteSession*>(self);
  session->protocol_main();
  session->close_connection();
  if (!session->ended()) session->finish();
  session->set_state(SessionState::Disconnected);
}

bool RemoteSession::run(const SessionSettings& settings) {
  {
    kernel::ScopedMutex lock(mutex_);
    if (started_) [[unlikely]] return false;
    started_ = true;
  }
  if (!copy_settings(settings)) [[unlikely]] {
    fail(SessionError::OutOfMemory);
    set_state(SessionState::Disconnected);
    return false;
  }
  set_state(SessionState::Connecting);
  thread_main(this);
  return true;
}

void RemoteSession::disconnect() { __atomic_store_n(&cancel_, true, __ATOMIC_RELEASE); }

void RemoteSession::wait() {
  kernel::Thread* thread = __atomic_exchange_n(&thread_, nullptr, __ATOMIC_ACQ_REL);
  if (thread) kernel::join(thread);
}

SessionState RemoteSession::state() const {
  kernel::ScopedMutex lock(mutex_);
  return state_;
}

SessionError RemoteSession::error() const {
  kernel::ScopedMutex lock(mutex_);
  return error_;
}

bool RemoteSession::copy_detail(String* out) const {
  kernel::ScopedMutex lock(mutex_);
  return out->assign(detail_.view());
}

bool RemoteSession::copy_title(String* out) const {
  kernel::ScopedMutex lock(mutex_);
  return out->assign(title_.view());
}

bool RemoteSession::copy_security(String* out) const {
  kernel::ScopedMutex lock(mutex_);
  return out->assign(security_.view());
}

uint64_t RemoteSession::cursor_serial() const {
  kernel::ScopedMutex lock(mutex_);
  return cursor_serial_;
}

bool RemoteSession::copy_cursor(RemoteCursor* out) const {
  kernel::ScopedMutex lock(mutex_);
  if (!has_cursor_) return false;
  out->pixels.clear();
  if (!out->pixels.append(cursor_.pixels.view())) [[unlikely]] return false;
  out->width = cursor_.width;
  out->height = cursor_.height;
  out->hot_x = cursor_.hot_x;
  out->hot_y = cursor_.hot_y;
  out->hidden = cursor_.hidden;
  return true;
}

bool RemoteSession::take_clipboard(String* out) {
  kernel::ScopedMutex lock(mutex_);
  if (!clipboard_in_new_) return false;
  if (!out->assign(clipboard_in_.view())) [[unlikely]] return false;
  clipboard_in_new_ = false;
  return true;
}

bool RemoteSession::take_bell() {
  kernel::ScopedMutex lock(mutex_);
  const bool rang = bell_;
  bell_ = false;
  return rang;
}

void RemoteSession::enqueue(const InputEvent& event) {
  if (view_only_ && event.kind != InputEvent::Kind::Refresh && event.kind != InputEvent::Kind::Resize && event.kind != InputEvent::Kind::Visible) return;
  kernel::ScopedMutex lock(mutex_);
  if (state_ != SessionState::Connected) return;
  if (input_head_ > 0 && input_head_ == input_.count()) {   // (all sent: start over at the front)
    input_.clear();
    input_head_ = 0;
  }
  if (input_.count() - input_head_ >= kMaxQueuedInput) [[unlikely]] return;   // (the server is not taking input: drop it rather than grow)
  (void)input_.push_back(event);
}

void RemoteSession::key(uint8_t usage, bool pressed, uint8_t modifiers) {
  InputEvent e;
  e.kind = InputEvent::Kind::Key;
  e.usage = usage;
  e.pressed = pressed;
  e.modifiers = modifiers;
  enqueue(e);
}

void RemoteSession::pointer(int32_t x, int32_t y, uint8_t buttons) {
  InputEvent e;
  e.kind = InputEvent::Kind::Pointer;
  e.x = x;
  e.y = y;
  e.buttons = buttons;
  {   // A move that follows a move with the same buttons replaces it: a fast pointer does not fill the queue with positions already passed.
    kernel::ScopedMutex lock(mutex_);
    if (state_ == SessionState::Connected && !view_only_ && input_.count() > input_head_) {
      InputEvent& last = input_[input_.count() - 1];
      if (last.kind == InputEvent::Kind::Pointer && last.buttons == buttons) {
        last.x = x;
        last.y = y;
        return;
      }
    }
  }
  enqueue(e);
}

void RemoteSession::wheel(int32_t x, int32_t y, uint8_t buttons, int32_t vertical, int32_t horizontal) {
  if (vertical == 0 && horizontal == 0) return;
  InputEvent e;
  e.kind = InputEvent::Kind::Wheel;
  e.x = x;
  e.y = y;
  e.buttons = buttons;
  e.vertical = vertical;
  e.horizontal = horizontal;
  enqueue(e);
}

void RemoteSession::type_character(uint32_t codepoint) {
  if (codepoint == 0 || codepoint > 0x10FFFF || (codepoint >= 0xD800 && codepoint < 0xE000)) [[unlikely]] return;
  InputEvent e;
  e.kind = InputEvent::Kind::Character;
  e.value = codepoint;
  enqueue(e);
}

void RemoteSession::set_clipboard(StringView text) {
  if (view_only_ || !settings_.clipboard) return;
  kernel::ScopedMutex lock(mutex_);
  if (state_ != SessionState::Connected) return;
  if (clipboard_out_.assign(text)) clipboard_out_new_ = true;
}

void RemoteSession::send_ctrl_alt_del() {
  InputEvent e;
  e.kind = InputEvent::Kind::CtrlAltDel;
  enqueue(e);
}

void RemoteSession::sync_locks(bool caps_lock, bool num_lock, bool scroll_lock) {
  InputEvent e;
  e.kind = InputEvent::Kind::Locks;
  e.value = (caps_lock ? 1u : 0u) | (num_lock ? 2u : 0u) | (scroll_lock ? 4u : 0u);
  enqueue(e);
}

bool RemoteSession::can_resize() const {
  if (state() != SessionState::Connected) return false;
  return protocol_can_resize();
}

bool RemoteSession::request_size(uint32_t width, uint32_t height) {
  if (width == 0 || height == 0 || width > 8192 || height > 8192 || !can_resize()) return false;
  InputEvent e;
  e.kind = InputEvent::Kind::Resize;
  e.value = width;
  e.value2 = height;
  enqueue(e);
  return true;
}

void RemoteSession::refresh() {
  InputEvent e;
  e.kind = InputEvent::Kind::Refresh;
  enqueue(e);
}

void RemoteSession::set_visible(bool visible) {
  InputEvent e;
  e.kind = InputEvent::Kind::Visible;
  e.value = visible ? 1 : 0;
  enqueue(e);
}

// --- for the protocols ------------------------------------------------------------------------------------------------------------------

uint64_t RemoteSession::now_ms() const { return stack_ ? stack_->now_ms() : 0; }

void RemoteSession::set_state(SessionState state) {
  if (reconnecting_ && state != SessionState::Connected && state != SessionState::Disconnected) state = SessionState::Reconnecting;
  {
    kernel::ScopedMutex lock(mutex_);
    if (state_ == state || state_ == SessionState::Disconnected) return;
    state_ = state;
    if (state != SessionState::Connected) {   // (input queued for a connection that is gone is not sent to the next one)
      input_.clear();
      input_head_ = 0;
      clipboard_out_new_ = false;
    }
  }
  notify();
}

bool RemoteSession::fail(SessionError error, StringView detail) {
  {
    kernel::ScopedMutex lock(mutex_);
    if (ended_) return false;
    ended_ = true;
    error_ = cancelled() ? SessionError::Cancelled : error;
    (void)detail_.assign(detail);
  }
  notify();
  return false;
}

void RemoteSession::finish(StringView detail) {
  {
    kernel::ScopedMutex lock(mutex_);
    if (ended_) return;
    ended_ = true;
    error_ = SessionError::None;
    (void)detail_.assign(detail);
  }
  notify();
}

bool RemoteSession::clear_failure() {
  close_connection();
  kernel::ScopedMutex lock(mutex_);
  if (cancelled()) return false;
  ended_ = false;
  error_ = SessionError::None;
  detail_.clear();
  return true;
}

bool RemoteSession::ended() const {
  kernel::ScopedMutex lock(mutex_);
  return ended_;
}

void RemoteSession::set_title(StringView title) {
  {
    kernel::ScopedMutex lock(mutex_);
    (void)title_.assign(title);
  }
  notify();
}

void RemoteSession::set_security(StringView text) {
  {
    kernel::ScopedMutex lock(mutex_);
    (void)security_.assign(text);
  }
  notify();
}

void RemoteSession::clipboard_from_server(StringView text) {
  {
    kernel::ScopedMutex lock(mutex_);
    if (!clipboard_in_.assign(text)) [[unlikely]] return;
    clipboard_in_new_ = true;
  }
  notify();
}

void RemoteSession::ring_bell() {
  {
    kernel::ScopedMutex lock(mutex_);
    bell_ = true;
  }
  notify();
}

void RemoteSession::set_cursor(const uint32_t* argb, uint32_t width, uint32_t height, uint32_t hot_x, uint32_t hot_y) {
  {
    kernel::ScopedMutex lock(mutex_);
    cursor_.pixels.clear();
    const uint64_t count = uint64_t{width} * height;
    if (!argb || count == 0 || count > 1024 * 1024 || !cursor_.pixels.append(ArrayView<const uint32_t>(argb, count))) {
      has_cursor_ = false;
    } else {
      cursor_.width = width;
      cursor_.height = height;
      cursor_.hot_x = hot_x < width ? hot_x : width - 1;
      cursor_.hot_y = hot_y < height ? hot_y : height - 1;
      cursor_.hidden = false;
      has_cursor_ = true;
    }
    ++cursor_serial_;
  }
  notify();
}

void RemoteSession::hide_cursor() {
  {
    kernel::ScopedMutex lock(mutex_);
    cursor_.pixels.clear();
    cursor_.width = cursor_.height = cursor_.hot_x = cursor_.hot_y = 0;
    cursor_.hidden = true;
    has_cursor_ = true;
    ++cursor_serial_;
  }
  notify();
}

void RemoteSession::default_cursor() { set_cursor(nullptr, 0, 0, 0, 0); }

bool RemoteSession::ask_credentials(CredentialFields fields, bool failed) {
  const SessionState before = state();
  if (!host_iface_.ask_credentials(fields, failed, &credentials_) || cancelled()) return fail(SessionError::NoCredentials);
  set_state(before);
  return true;
}

bool RemoteSession::ask_new_password(StringView refusal, String* new_password) {
  const SessionState before = state();
  const PasswordChangeQuestion question{credentials_.user.view(), credentials_.domain.view(), refusal};
  if (!host_iface_.ask_new_password(question, new_password) || cancelled()) return fail(SessionError::NoCredentials);
  set_state(before);
  return true;
}

bool RemoteSession::next_input(InputEvent* out) {
  kernel::ScopedMutex lock(mutex_);
  if (input_head_ >= input_.count()) return false;
  *out = input_[input_head_++];
  return true;
}

bool RemoteSession::take_outgoing_clipboard(String* out) {
  kernel::ScopedMutex lock(mutex_);
  if (!clipboard_out_new_) return false;
  if (!out->assign(clipboard_out_.view())) [[unlikely]] return false;
  clipboard_out_new_ = false;
  return true;
}

bool RemoteSession::pump_input() {
  if (pumping_ || !io_) return true;
  pumping_ = true;
  bool ok = true;
  InputEvent event;
  while (ok && next_input(&event)) ok = send_input(event);
  if (ok) {
    String text(allocator_);
    if (take_outgoing_clipboard(&text)) ok = send_clipboard(text.view());
  }
  if (ok) ok = protocol_poll();
  pumping_ = false;
  return ok;
}

// --- the connection ----------------------------------------------------------------------------------------------------------------------

bool RemoteSession::open_connection() {
  set_state(SessionState::Connecting);
  if (!env_.network) [[unlikely]] return fail(SessionError::Unreachable, "no network");
  SharedPointer<ITcpSocket> socket;
  INetworkStack* stack = nullptr;
  const filesystem::Status status = env_.network->connect(target_host(), target_port(), kConnectTimeoutMs, &socket, &stack);
  if (cancelled()) return fail(SessionError::Cancelled);
  if (status != filesystem::Status::Ok || !socket || !stack) return fail(status == filesystem::Status::OutOfMemory ? SessionError::OutOfMemory : SessionError::Unreachable);
  tcp_ = util::move(socket);
  stack_ = stack;
  io_ = tcp_.get();
  rx_start_ = rx_end_ = 0;
  return true;
}

void RemoteSession::close_connection() {
  if (tls_) tls_->close();
  else if (tcp_) tcp_->close();
  io_ = nullptr;
  tls_ = UniquePointer<TlsSocket>();
  tcp_ = SharedPointer<ITcpSocket>();
}

void RemoteSession::wait_for_network() {
  if (!stack_) return;
  const uint64_t seen = stack_->progress();
  stack_->poll();
  const uint32_t wait = poll_interval_ms_ && poll_interval_ms_ < 4000 ? poll_interval_ms_ : 4000;
  if (stack_->serviced() && stack_->wait_for_progress(seen, wait)) return;
  kernel::sleep_us(1000);
}

bool RemoteSession::input_waiting() const { return rx_end_ > rx_start_ || (io_ && io_->available() > 0); }

bool RemoteSession::refill(bool idle, uint64_t* last_activity) {
  for (;;) {
    if (cancelled()) return fail(SessionError::Cancelled);
    if (!io_) [[unlikely]] return fail(SessionError::ConnectionLost);
    const uint32_t got = io_->receive(ByteView(rx_, sizeof rx_));
    if (got) {
      rx_start_ = 0;
      rx_end_ = got;
      *last_activity = now_ms();
      return true;
    }
    if (io_->failed()) {
      if (tls_ && tls_->error() != TlsError::None && tls_->error() != TlsError::Transport && tls_->error() != TlsError::Truncated) return fail(SessionError::Tls, tls_error_detail(*tls_));
      return fail(SessionError::ConnectionLost);
    }
    if (io_->peer_closed() || !io_->is_connected()) return fail(SessionError::ServerClosed);
    if (state() == SessionState::Connected && !pump_input()) return false;
    if (!idle && now_ms() - *last_activity > kReadTimeoutMs) return fail(SessionError::ConnectionLost, "the computer stopped answering");
    wait_for_network();
  }
}

bool RemoteSession::read(ByteView out, bool idle) {
  uint64_t done = 0;
  uint64_t last_activity = now_ms();
  while (done < out.size()) {
    if (rx_start_ == rx_end_ && !refill(idle && done == 0, &last_activity)) return false;
    uint64_t n = rx_end_ - rx_start_;
    if (n > out.size() - done) n = out.size() - done;
    (void)out.subview(done, n).copy_from(ConstByteView(rx_, sizeof rx_).subview(rx_start_, n));
    rx_start_ += static_cast<uint32_t>(n);
    done += n;
  }
  return true;
}

bool RemoteSession::read_u8(uint8_t* out, bool idle) { return read(ByteView(out, 1), idle); }

bool RemoteSession::read_be16(uint16_t* out) {
  uint8_t b[2];
  if (!read(ByteView(b, 2))) return false;
  *out = static_cast<uint16_t>((b[0] << 8) | b[1]);
  return true;
}

bool RemoteSession::read_be32(uint32_t* out) {
  uint8_t b[4];
  if (!read(ByteView(b, 4))) return false;
  *out = (uint32_t{b[0]} << 24) | (uint32_t{b[1]} << 16) | (uint32_t{b[2]} << 8) | b[3];
  return true;
}

bool RemoteSession::read_le16(uint16_t* out) {
  uint8_t b[2];
  if (!read(ByteView(b, 2))) return false;
  *out = static_cast<uint16_t>(b[0] | (b[1] << 8));
  return true;
}

bool RemoteSession::read_le32(uint32_t* out) {
  uint8_t b[4];
  if (!read(ByteView(b, 4))) return false;
  *out = b[0] | (uint32_t{b[1]} << 8) | (uint32_t{b[2]} << 16) | (uint32_t{b[3]} << 24);
  return true;
}

bool RemoteSession::read_append(ByteBuffer* out, uint64_t count) {
  const uint64_t at = out->size();
  if (!out->append_unwritten(count)) [[unlikely]] return fail(SessionError::OutOfMemory);
  return read(out->writable_view().subview(at, count));
}

bool RemoteSession::skip(uint64_t count) {
  uint8_t scratch[512];
  while (count) {
    const uint64_t n = count < sizeof scratch ? count : sizeof scratch;
    if (!read(ByteView(scratch, n))) return false;
    count -= n;
  }
  return true;
}

bool RemoteSession::write(ConstByteView data) {
  uint64_t done = 0;
  uint64_t last_activity = now_ms();
  while (done < data.size()) {
    if (cancelled()) return fail(SessionError::Cancelled);
    if (!io_) [[unlikely]] return fail(SessionError::ConnectionLost);
    const uint32_t sent = io_->send(data.subview(done));
    if (sent) {
      done += sent;
      last_activity = now_ms();
      continue;
    }
    if (io_->failed()) return fail(SessionError::ConnectionLost);
    if (!io_->is_connected()) return fail(SessionError::ServerClosed);
    if (now_ms() - last_activity > kWriteTimeoutMs) return fail(SessionError::ConnectionLost, "the computer stopped taking data");
    wait_for_network();
  }
  return true;
}

void RemoteSession::write_final(ConstByteView data) {
  if (!io_ || !stack_) return;
  uint64_t done = 0;
  const uint64_t started = now_ms();
  while (done < data.size() && io_->is_connected() && !io_->failed()) {
    done += io_->send(data.subview(done));
    if (done == data.size() || now_ms() - started > 500) break;
    wait_for_network();
  }
  // Give the stack a moment to put it on the wire before the connection is closed.
  for (uint32_t i = 0; i < 20 && io_->unsent_or_unacknowledged() > 0 && now_ms() - started <= 500; ++i) wait_for_network();
}

bool RemoteSession::start_tls(StringView scheme, void (*configure)(TlsConfig& config, void* context), void* context) {
  set_state(SessionState::Securing);
  if (!tcp_ || !stack_ || tls_) [[unlikely]] return fail(SessionError::Protocol);
  if (rx_start_ != rx_end_) [[unlikely]] return fail(SessionError::Protocol, "the computer sent data before the TLS handshake");
  if (!env_.random) [[unlikely]] return fail(SessionError::Tls, "no random numbers");
  // The host as the certificate must name it: a name (also sent as SNI), or an address (RFC 6066 forbids SNI for those).
  Ipv4Address v4;
  Ipv6Address v6{};
  String host(allocator_);
  if (!host.assign(target_host())) [[unlikely]] return fail(SessionError::OutOfMemory);
  const bool is_v4 = parse_ipv4(host.view(), &v4);
  StringView bare = host.view();   // (an IPv6 address may come in brackets)
  if (bare.size() >= 2 && bare[0] == '[' && bare[bare.size() - 1] == ']') bare = bare.substr(1, bare.size() - 2);
  const bool is_v6 = !is_v4 && parse_ipv6(bare, &v6);
  TlsConfig config;
  config.server_name = is_v4 || is_v6 ? nullptr : host.c_str();
  config.verify_certificates = false;   // (checked below, where a certificate the roots do not vouch for can be put to the user)
  config.skip_hostname_check = true;
  config.trust = env_.roots;
  config.random = env_.random;
  config.handshake_timeout_ms = kTlsTimeoutMs;
  if (configure) configure(config, context);
  tls_ = UniquePointer<TlsSocket>::make(allocator_, *stack_, allocator_, config, SharedPointer<ITcpSocket>(tcp_));
  if (!tls_) [[unlikely]] return fail(SessionError::OutOfMemory);
  io_ = tls_.get();
  while (!tls_->handshake_complete()) {
    if (cancelled()) return fail(SessionError::Cancelled);
    if (tls_->failed()) return fail(SessionError::Tls, tls_error_detail(*tls_));
    if (tls_->peer_closed()) return fail(SessionError::Tls, "the computer closed the connection during the TLS handshake");
    (void)tls_->is_connected();   // (moves the handshake on)
    wait_for_network();
  }

  // Anonymous TLS (`configure` asked for it with TlsConfig::anonymous, and only then does TLS agree to it): no certificate, no identity to check.
  // The protocol tells the user so in its security text.
  if (tls_->anonymous()) return true;

  // The server's identity: a chain to a trusted root for the name (or address) it was reached by...
  ConstByteView certs[8];
  uint32_t count = tls_->server_chain_length();
  if (count > 8) count = 8;
  for (uint32_t i = 0; i < count; ++i) certs[i] = tls_->server_chain_certificate(i);
  if (count == 0 || certs[0].empty()) [[unlikely]] return fail(SessionError::Tls, "the computer sent no certificate");
  crypto::VerifyOptions options;
  options.now = unix_seconds();
  options.hostname = config.server_name;
  if (is_v4) options.ipv4 = v4.value();
  if (is_v6) {
    options.has_ipv6 = true;
    for (uint32_t i = 0; i < 16; ++i) options.ipv6[i] = v6.bytes[i];
  }
  crypto::CertStatus status = crypto::CertStatus::UntrustedRoot;
  if (env_.roots) status = crypto::verify_chain(certs, count, *env_.roots, options);
  if (status == crypto::CertStatus::Ok) return true;
  // ...or the certificate a trusted server named for this one...
  IdentityQuestion question;
  crypto::hash(crypto::HashKind::Sha256, certs[0], question.fingerprint);
  if (has_pin_ && crypto::equal_constant_time(pinned_, question.fingerprint, 32)) return true;
  // ...or the certificate accepted for this server before, or the user's word.
  question.certificate = certs[0];
  question.status = status;
  return confirm_identity(scheme, question);
}

bool RemoteSession::confirm_identity(StringView scheme, IdentityQuestion& question) {
  question.host = target_host();
  question.port = target_port();
  question.protocol = protocol_;
  String key(allocator_);
  if (!key.assign(scheme) || !key.push_back(':') || !key.append(target_host()) || !key.push_back(':') || !key.append_uint(target_port())) [[unlikely]]
    return fail(SessionError::OutOfMemory);
  for (const Accepted& a : accepted_.view())   // (asked and accepted in this session already: a reconnection, a redirection back)
    if (a.key.view().equals(key.view()) && crypto::equal_constant_time(a.fingerprint, question.fingerprint, 32)) return true;
  if (env_.trust) {
    if (!env_.trust->ask_first(key.view())) [[unlikely]] return fail(SessionError::OutOfMemory);
    const HostTrust::Result result = env_.trust->check(key.view(), question.fingerprint);
    if (result == HostTrust::Result::Match || result == HostTrust::Result::New) return true;
    if (result == HostTrust::Result::OutOfMemory) [[unlikely]] return fail(SessionError::OutOfMemory);
    question.changed = result == HostTrust::Result::Changed;
  }
  if (!host_iface_.ask_identity(question) || cancelled()) return fail(SessionError::IdentityRejected);
  if (env_.trust) (void)env_.trust->confirm(key.view());
  Accepted accepted(allocator_);
  if (accepted.key.assign(key.view())) {
    for (int i = 0; i < 32; ++i) accepted.fingerprint[i] = question.fingerprint[i];
    (void)accepted_.push_back(util::move(accepted));   // (if memory ran out the user is only asked again next time)
  }
  return true;
}

bool RemoteSession::confirm_server_key(StringView scheme, ConstByteView material, const uint8_t fingerprint[32]) {
  set_state(SessionState::Securing);
  IdentityQuestion question;
  question.certificate = material;
  question.status = crypto::CertStatus::UntrustedRoot;
  question.key_only = true;
  for (int i = 0; i < 32; ++i) question.fingerprint[i] = fingerprint[i];
  return confirm_identity(scheme, question);
}

bool RemoteSession::set_target(StringView host, uint16_t port) {
  if (!target_host_.assign(host)) [[unlikely]] return false;
  target_port_ = host.empty() ? 0 : port;
  return true;
}

void RemoteSession::pin_certificate(ConstByteView certificate) {
  has_pin_ = !certificate.empty();
  if (has_pin_) crypto::hash(crypto::HashKind::Sha256, certificate, pinned_);
  else
    for (uint8_t& b : pinned_) b = 0;
}

void RemoteSession::set_reconnecting(bool on) { reconnecting_ = on; }

bool RemoteSession::pause_ms(uint32_t ms) {
  for (uint32_t waited = 0; waited < ms; waited += 10) {
    if (cancelled()) return false;
    kernel::sleep_us(10000);
  }
  return !cancelled();
}

ConstByteView RemoteSession::server_certificate() const { return tls_ ? tls_->server_certificate() : ConstByteView(); }

}  // namespace network::remote
