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

// Remote Desktop: shows the screen of another computer and works it with this keyboard and mouse, over RDP (Windows' Remote Desktop) or
// VNC (RFB). See docs/RemoteDesktop.md.
//
// The row under the menu picks the protocol, the computer ("host", "host:port", "[IPv6]:port") and the user name; Connect starts a session
// (network::remote::RemoteSession) on a thread of its own, which asks this window for a password or about an unknown certificate when it
// needs to (the questions are dialogs; the session's thread waits for the answers). The screen fills the rest of the window, at its actual
// size, with scroll bars when it is larger. While the screen has the keyboard focus every key goes to the remote computer - presses and
// releases, Tab, Escape and the Windows key included - except the desktop's own shortcuts, and Ctrl+Alt+Home, which gives the keyboard back
// (the focus goes to the Computer box). Clipboard text goes both ways while the session runs (Options > Share Clipboard).
#pragma once
#include "Desktop/CredentialsDialog.hpp"
#include "Desktop/TransferDialogs.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/DropDown.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/Menu.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/ScrollBar.hpp"
#include "Gui/Controls/TextBox.hpp"
#include "Gui/NoticeDialog.hpp"
#include "Gui/Windows/Frame.hpp"
#include "Kernel/Sync.hpp"
#include "Network/RemoteDesktop/RemoteSession.hpp"

namespace desktop {

class RemoteDesktop;

// The remote computer's screen: paints the session's framebuffer, draws its pointer, and sends the mouse and the keys.
class RemoteScreenView : public gui::Control {
 public:
  RemoteScreenView(allocators::IAllocator& allocator, RemoteDesktop& owner);

  // The session shown (nullptr: none; the view then says `message`). Set on the interface's thread.
  void set_session(network::remote::RemoteSession* session);
  void set_message(StringView message);
  // The top left of the screen that shows (when it is larger than the view).
  void set_scroll(int32_t x, int32_t y);
  int32_t scroll_x() const { return scroll_x_; }
  int32_t scroll_y() const { return scroll_y_; }
  // Takes a new pointer picture from the session, if there is one. On the interface's thread.
  void update_cursor();
  // Sends a release for every key held down (the focus is leaving, or the session ends).
  void release_keys();

  bool focusable() const override { return true; }
  bool wants_raw_keys() const override;
  void on_raw_key(const gui::KeyArgs& args, bool pressed) override;
  bool on_key(const gui::KeyArgs& args) override;
  void on_focus_changed(bool focused) override;
  void paint(gui::Painter& painter) override;
  void on_mouse_move(const gui::MouseArgs& args) override;
  void on_mouse_down(const gui::MouseArgs& args) override;
  void on_mouse_up(const gui::MouseArgs& args) override;
  void on_mouse_wheel(const gui::MouseArgs& args) override;
  gui::CursorShape cursor_shape(int32_t x, int32_t y) const override;
  bool cursor_image(graphics::Surface* image, gui::Point* hot) const override;

 private:
  void send_pointer(int32_t x, int32_t y);
  static uint8_t button_bit(gui::MouseButton button);

  RemoteDesktop& owner_;
  network::remote::RemoteSession* session_ = nullptr;
  String message_;
  int32_t scroll_x_ = 0, scroll_y_ = 0;
  uint8_t buttons_ = 0;
  int32_t last_x_ = 0, last_y_ = 0;   // where the remote pointer was put last (remote screen pixels)
  uint8_t held_[32] = {};          // the keys pressed on the remote computer (a bit per HID usage)
  mutable List<uint32_t> cursor_pixels_;   // the remote pointer (0xAARRGGBB; mutable: cursor_image() hands out a Surface, which has only writable views)
  uint32_t cursor_width_ = 0, cursor_height_ = 0;
  gui::Point cursor_hot_{0, 0};
  bool cursor_custom_ = false, cursor_hidden_ = false;
  uint64_t cursor_serial_ = 0;
};

class RemoteDesktop : public gui::Frame, private network::remote::ISessionHost {
 public:
  explicit RemoteDesktop(allocators::IAllocator& allocator);
  ~RemoteDesktop();

  // What sessions are made with (the network, random numbers, the root certificates, the identities accepted so far, the time). Must outlive
  // the window. Without one Connect says the network is not available.
  void set_environment(const network::remote::SessionEnvironment* environment) { environment_ = environment; }
  // The clipboard text goes through (nullptr: the window's own).
  void set_system_clipboard(kernel::Clipboard* clipboard) { system_clipboard_ = clipboard; }
  // Where About and other notices are shown (nullptr: a dialog of their own).
  void set_notices(gui::NoticeDialog* notices) { notices_ = notices; }

  // --- The connection
  // Connects to `computer` ("host", "host:port", "[address]:port") with `protocol`, signing in as `user` (may be empty). Leaves the session
  // there was. False, with the reason in the status bar, if the computer cannot be read or the session cannot start.
  bool connect(network::remote::Protocol protocol, StringView computer, StringView user);
  // What the Connect button does: connects to what the row under the menu says.
  bool connect_now();
  void disconnect();
  bool reconnect();
  bool connected() const;
  network::remote::RemoteSession* session() { return session_.get(); }

  // --- Commands
  void send_ctrl_alt_del();
  void refresh_screen();
  void toggle_clipboard();
  void toggle_view_only();
  // RDP's redirection, each for the next connection: the remote sound here (on), this microphone there (off), the Desktop folder as a drive
  // there (off: the remote computer could read and change its files), this computer's printers there (on).
  void toggle_sound();
  void toggle_microphone();
  void toggle_desktop_folder();
  void toggle_printers();
  // Gives the keyboard back to this computer: the focus goes to the Computer box.
  void release_keyboard();
  // Puts the keyboard focus on the remote screen.
  void focus_screen();
  void about();

  // Called now and then (by the desktop's tick): passes on this computer's clipboard when it changed.
  void tick();
  // Carries out what the session reported: the state, the picture, the pointer, the clipboard, the bell, questions. (Runs by itself when the
  // session says something changed; public for tests.)
  void process_events();

  // For tests and the desktop.
  gui::MenuBar& menu_bar() { return menu_; }
  gui::DropDown& protocol_box() { return protocol_; }
  gui::TextBox& computer_box() { return computer_; }
  gui::TextBox& user_box() { return user_; }
  gui::Button& connect_button() { return connect_; }
  gui::Button& disconnect_button() { return disconnect_; }
  gui::Label& status_label() { return status_; }
  gui::Label& security_label() { return security_; }
  RemoteScreenView& screen() { return screen_; }
  CredentialsDialog& credentials_dialog() { return credentials_; }
  ServerIdentityDialog& identity_dialog() { return identity_; }
  bool clipboard_shared() const { return share_clipboard_; }
  bool view_only() const { return view_only_; }
  bool sound_played() const { return play_sound_; }
  bool microphone_used() const { return use_microphone_; }
  bool desktop_shared() const { return share_desktop_; }
  bool printers_shared() const { return share_printers_; }

  bool on_key(const gui::KeyArgs& args) override;
  void layout() override;
  bool close_requested() override;

 private:
  friend class RemoteScreenView;
  template <void (RemoteDesktop::*Method)()>
  static void call(void* self, gui::Control&) { (static_cast<RemoteDesktop*>(self)->*Method)(); }
  template <bool (RemoteDesktop::*Method)()>
  static void call_bool(void* self, gui::Control&) { (void)(static_cast<RemoteDesktop*>(self)->*Method)(); }

  // ISessionHost, on the session's thread.
  void session_changed() override;
  bool ask_credentials(network::remote::CredentialFields fields, bool failed, network::remote::Credentials* credentials) override;
  bool ask_identity(const network::remote::IdentityQuestion& question) override;

  void build_menus();
  void wake();
  static void on_events(void* self, gui::Control&);
  static void on_credentials_done(void* self, gui::Control&);
  static void on_identity_done(void* self, gui::Control&);
  void close_now();
  void end_session();
  void update_commands();
  void update_status();
  void update_scroll();
  void show_question();
  void say(StringView text);
  kernel::Clipboard* clipboard_to_use();
  // Asks the session for a remote desktop the size of the view, when it can change it and the view changed.
  void follow_view_size();
  void ring_bell();
  void notify(gui::NoticeKind kind, StringView text);
  void manager_changed() override;

  const network::remote::SessionEnvironment* environment_ = nullptr;
  kernel::Clipboard* system_clipboard_ = nullptr;
  gui::NoticeDialog* notices_ = nullptr;
  UniquePointer<network::remote::RemoteSession> session_;

  gui::MenuBar menu_;
  gui::Panel connect_row_, status_bar_, screen_area_;
  gui::Label protocol_label_, computer_label_, user_label_, status_, security_;
  gui::DropDown protocol_;
  gui::TextBox computer_, user_;
  gui::Button connect_, disconnect_;
  RemoteScreenView screen_;
  gui::ScrollBar hscroll_, vscroll_;
  CredentialsDialog credentials_;
  ServerIdentityDialog identity_;
  gui::MenuItem *connect_item_ = nullptr, *disconnect_item_ = nullptr, *reconnect_item_ = nullptr, *clipboard_item_ = nullptr, *view_only_item_ = nullptr,
                *sound_item_ = nullptr, *microphone_item_ = nullptr, *desktop_item_ = nullptr, *printers_item_ = nullptr,
                *refresh_item_ = nullptr, *cad_item_ = nullptr, *release_item_ = nullptr, *focus_item_ = nullptr;

  // The last connection (for Reconnect) and what is shown.
  network::remote::Protocol last_protocol_ = network::remote::Protocol::Rdp;
  String last_computer_, last_user_, host_text_, title_text_;
  network::remote::SessionState shown_state_ = network::remote::SessionState::Idle;
  uint64_t shown_generation_ = 0;
  bool share_clipboard_ = true, view_only_ = false, was_connected_ = false;
  bool play_sound_ = true, use_microphone_ = false, share_desktop_ = false, share_printers_ = true;
  uint32_t asked_width_ = 0, asked_height_ = 0;   // the remote desktop size last asked for (follow_view_size())
  uint64_t clipboard_sequence_ = 0;   // the local clipboard as last passed on (or set from the server)

  // The questions the session's thread waits on (under question_mutex_).
  enum class Question : uint8_t { None, Credentials, Identity };
  enum class Answer : uint8_t { Waiting, Yes, No };
  mutable kernel::Mutex question_mutex_;
  Question question_ = Question::None;
  Answer answer_ = Answer::Waiting;
  bool question_shown_ = false, abandon_questions_ = false;
  network::remote::CredentialFields question_fields_ = network::remote::CredentialFields::Password;
  bool question_failed_ = false, question_changed_ = false, question_key_only_ = false;
  String question_user_, answer_user_, answer_password_;
  uint8_t question_fingerprint_[32] = {};
  // Waking the interface's thread.
  bool events_ = false, dispatched_ = false;
};

}  // namespace desktop
