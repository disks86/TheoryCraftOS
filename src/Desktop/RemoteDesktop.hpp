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
// size with scroll bars when it is larger (View > Actual Size, Ctrl+Alt+Page Up), or scaled to the window keeping its shape (View > Scale to
// Window, Ctrl+Alt+Page Down). While the screen has the keyboard focus every key goes to the remote computer - presses and releases, Tab,
// Escape and the Windows key included - except the desktop's own shortcuts, those two, and Ctrl+Alt+Home, which gives the keyboard back
// (the focus goes to the Computer box); when it gets the focus the remote computer's Caps Lock, Num Lock and Scroll Lock are brought in line
// with this keyboard's. Clipboard text goes both ways while the session runs (Options > Share Clipboard). The computers connected to last are
// on the File menu (RemoteDesktopSettings, kept in /AppStore/RemoteDesktop with the view chosen).
//
// File > Start Remote Program... runs one program of an RDP server as windows of this desktop instead (RemoteApp, MS-RDPERP: see Desktop/RemoteApps.hpp):
// the window keeps the connection's model and hands it to the desktop (IRemoteAppDesktop), which gives each of the program's windows a frame and a taskbar
// button of its own; the window itself shows the connection's state, and an Execute Result that is not a success is said and ends the connection.
#pragma once
#include "Desktop/CredentialsDialog.hpp"
#include "Desktop/RemoteDesktopSettings.hpp"
#include "Desktop/RemoteProgramDialog.hpp"
#include "Desktop/RemotePrintDialog.hpp"
#include "Desktop/RemoteScreenScaler.hpp"
#include "Desktop/TransferDialogs.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/DropDown.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/Menu.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/ScrollBar.hpp"
#include "Gui/Controls/TextBox.hpp"
#include "Gui/MessageDialog.hpp"
#include "Gui/NoticeDialog.hpp"
#include "Gui/Windows/Frame.hpp"
#include "Kernel/Sync.hpp"
#include "Network/RemoteDesktop/EasyPrint.hpp"
#include "Network/RemoteDesktop/RemoteSession.hpp"

namespace network::remote::rdp {
class RemoteApps;
}

namespace desktop {

class RemoteDesktop;

// Where a RemoteApp connection's windows are shown (the desktop: Desktop/RemoteApps.hpp's RemoteAppHost). Called on the interface's thread.
class IRemoteAppDesktop {
 public:
  // Shows the model's windows as the desktop's; false if no more can be shown now. The model stays until hide_remote_apps().
  virtual bool show_remote_apps(network::remote::rdp::RemoteApps& apps) = 0;
  virtual void hide_remote_apps(network::remote::rdp::RemoteApps& apps) = 0;
  // The size of the area the windows go in: the remote desktop is made this size.
  virtual void remote_apps_area(uint32_t* width, uint32_t* height) = 0;

 protected:
  ~IRemoteAppDesktop() = default;
};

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
  // Tells the remote computer the state of this keyboard's lock keys (Window::lock_keys()), so its Caps Lock, Num Lock and Scroll Lock agree:
  // when the screen gets the focus and when the connection is made. Nothing while not connected or view only.
  void send_lock_keys();

  // --- Scaling. Scaled, the remote screen is shown as large as the view lets it be with its shape kept, centred, the rest of the view (the
  // letterbox) in the theme's backdrop; the mouse is mapped back to the remote screen's pixels and clicks in the letterbox go nowhere.
  void set_scaled(bool scaled);
  bool scaled() const { return scaled_; }
  // Part of the remote screen changed (framebuffer pixels, from RemoteFramebuffer::take_damage()): only that is scaled again.
  void add_damage(const graphics::Rect2D& damage);
  // Where the scaled picture was last shown in the view (0 x 0: not shown scaled).
  graphics::Rect2D picture_rect() const { return picture_; }
  // The remote screen pixel at (x, y) of the view. Scaled: false if that is in the letterbox (or nothing was shown yet), with the nearest
  // pixel of the picture in the outputs. At the actual size it is the pixel under (x, y) scrolled, whatever it is.
  bool to_remote(int32_t x, int32_t y, int32_t* remote_x, int32_t* remote_y) const;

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
  void on_mouse_wheel_x(const gui::MouseArgs& args) override { on_mouse_wheel(args); }
  gui::CursorShape cursor_shape(int32_t x, int32_t y) const override;
  bool cursor_image(graphics::Surface* image, gui::Point* hot) const override;
  void describe(gui::ControlDescription* out) const override;

 private:
  void send_pointer(int32_t x, int32_t y);
  static uint8_t button_bit(gui::MouseButton button);
  // The scaled picture (with the framebuffer's mutex held): sized for the remote screen in the view, what changed scaled again. False if
  // there is none to show.
  bool update_scaled(network::remote::RemoteFramebuffer& fb);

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
  // Scaling (on the interface's thread, under the UI lock).
  bool scaled_ = false;
  RemoteScreenScaler scaler_;
  List<uint32_t> scaled_pixels_;         // the picture as shown: scaler_.width() x scaler_.height()
  graphics::Rect2D picture_{};           // where it was shown in the view
  uint64_t scaled_generation_ = 0;       // the framebuffer's generation it was made from
  graphics::Rect2D pending_{};           // framebuffer pixels changed since it was made (empty: none)
  bool pending_all_ = true;              // all of it must be made again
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
  // Where RemoteApp programs' windows go (nullptr: none can be started).
  void set_remote_app_desktop(IRemoteAppDesktop* desktop) { remote_app_desktop_ = desktop; }
  // Where the settings are kept (the recent connections and the view; filesystem::layout::kRemoteDesktopSettings). Null: nowhere (they last
  // as long as the window). They are read from there now, and again whenever a menu opens (another Remote Desktop window may have changed
  // them).
  void set_file_system(filesystem::IFileSystem* files);
  const RemoteDesktopSettings& settings() const { return settings_; }

  // --- The connection
  // Connects to `computer` ("host", "host:port", "[address]:port") with `protocol`, signing in as `user` (may be empty). Leaves the session
  // there was. False, with the reason in the status bar, if the computer cannot be read or the session cannot start.
  bool connect(network::remote::Protocol protocol, StringView computer, StringView user);
  // What the Connect button does: connects to what the row under the menu says.
  bool connect_now();
  // Runs `program` (a path or a published program's alias, ||name) on the RDP server `computer` as windows of the desktop, with `arguments`, in
  // `folder` (both may be empty). False, with the reason in the status bar, as connect().
  bool connect_program(StringView computer, StringView user, StringView program, StringView arguments, StringView folder);
  // File > Start Remote Program...: the dialog that asks for those.
  void start_remote_program();
  // The connection runs a RemoteApp program (its model while it does; null otherwise).
  bool running_program() const { return program_mode_; }
  network::remote::rdp::RemoteApps* remote_apps() { return program_mode_ ? apps_.get() : nullptr; }
  RemoteProgramDialog& program_dialog() { return program_dialog_; }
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
  void toggle_smart_cards();
  void toggle_ports();
  // The remote screen at its actual size (scroll bars when it is larger than the window), or scaled to the window. Remembered in the settings.
  void show_actual_size();
  void scale_to_window();
  bool scaled() const { return screen_.scaled(); }
  // Connects to the recent connection `index` (0: the most recent): fills the row under the menu with it and connects.
  bool connect_recent(uint32_t index);
  // Asks whether to clear the list of recent connections (a question whose default leaves it as it is); clear_recent_now() does it.
  void clear_recent();
  void clear_recent_now();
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
  // What the sessions ask the window (their questions, on their own thread): for tests that ask without a session.
  network::remote::ISessionHost& session_questions() { return *this; }
  ServerIdentityDialog& identity_dialog() { return identity_; }
  gui::MessageDialog& clear_recent_question() { return clear_question_; }
  gui::ScrollBar& horizontal_scroll_bar() { return hscroll_; }
  gui::ScrollBar& vertical_scroll_bar() { return vscroll_; }
  // Easy Print: the questions remote programs ask about this computer's printers, and the dialog that shows them (process_events()).
  network::remote::PrintPrompts& print_prompts() { return print_prompts_; }
  RemotePrintDialog& print_dialog() { return print_dialog_; }
  bool clipboard_shared() const { return share_clipboard_; }
  bool view_only() const { return view_only_; }
  bool sound_played() const { return play_sound_; }
  bool microphone_used() const { return use_microphone_; }
  bool desktop_shared() const { return share_desktop_; }
  bool printers_shared() const { return share_printers_; }
  bool smart_cards_shared() const { return share_smart_cards_; }
  bool ports_shared() const { return share_ports_; }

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
  // An expired password: the sign-in dialog as "Change Password" (CredentialsDialog::Style::NewPassword), the refusal in its note.
  bool ask_new_password(const network::remote::PasswordChangeQuestion& question, String* new_password) override;

  void build_menus();
  void menus_opening();
  // The recent connections on the File menu, after Reconnect (made again each time a menu opens).
  void rebuild_recent_items();
  void load_settings();
  void save_settings();
  // A connection was made: it goes to the front of the recent ones.
  void remember_connection();
  void set_scaled(bool scaled);
  static void on_recent(void* slot, gui::Control&);
  static void on_clear_answered(void* self, gui::Control&);
  // The shortcuts that work also while the remote screen has the keyboard (RemoteScreenView::on_raw_key): true if `args` was one.
  bool window_shortcut(const gui::KeyArgs& args);
  void wake();
  static void on_events(void* self, gui::Control&);
  static void on_credentials_done(void* self, gui::Control&);
  static void on_identity_done(void* self, gui::Control&);
  void close_now();
  bool start_session(network::remote::Protocol protocol, StringView computer, StringView user, bool program);
  static void on_program_dialog_done(void* self, gui::Control&);
  // RemoteApp: the Execute Result (said once), and the windows taken off the desktop when the connection ended.
  void process_program();
  void hide_program();
  void end_session();
  void update_commands();
  void update_status();
  void update_scroll();
  void show_question();
  // Easy Print: the printing preferences a remote program asked for, one dialog at a time (the others wait their turn in print_prompts_).
  void process_print_prompts();
  static void on_print_dialog_done(void* self, gui::Control&);
  static void on_print_prompts(void* self);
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
  // RemoteApp: where the windows go, the connection's model, what was started.
  IRemoteAppDesktop* remote_app_desktop_ = nullptr;
  UniquePointer<network::remote::rdp::RemoteApps> apps_;
  RemoteProgramDialog program_dialog_;
  String last_program_, last_arguments_, last_folder_;
  bool program_mode_ = false, program_shown_ = false, exec_reported_ = false;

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
  network::remote::PrintPrompts print_prompts_;
  RemotePrintDialog print_dialog_;
  gui::MenuItem *connect_item_ = nullptr, *disconnect_item_ = nullptr, *reconnect_item_ = nullptr, *clipboard_item_ = nullptr, *view_only_item_ = nullptr,
                *sound_item_ = nullptr, *microphone_item_ = nullptr, *desktop_item_ = nullptr, *printers_item_ = nullptr, *smart_cards_item_ = nullptr, *ports_item_ = nullptr,
                *refresh_item_ = nullptr, *cad_item_ = nullptr, *release_item_ = nullptr, *focus_item_ = nullptr, *actual_size_item_ = nullptr,
                *scale_item_ = nullptr, *clear_recent_item_ = nullptr, *program_item_ = nullptr;
  // The settings, and the recent connections' items on the File menu (each runs on_recent() with its slot).
  filesystem::IFileSystem* files_ = nullptr;
  RemoteDesktopSettings settings_;
  struct RecentSlot {
    RemoteDesktop* owner;
    uint32_t index;
  };
  RecentSlot recent_slots_[RemoteDesktopSettings::kMaxRecent] = {};
  gui::MenuItem* recent_items_[RemoteDesktopSettings::kMaxRecent] = {};
  gui::MenuItem* recent_separator_ = nullptr;
  uint32_t recent_shown_ = 0;
  gui::MessageDialog clear_question_;

  // The last connection (for Reconnect) and what is shown.
  network::remote::Protocol last_protocol_ = network::remote::Protocol::Rdp;
  String last_computer_, last_user_, host_text_, title_text_;
  network::remote::SessionState shown_state_ = network::remote::SessionState::Idle;
  uint64_t shown_generation_ = 0;
  bool share_clipboard_ = true, view_only_ = false, was_connected_ = false;
  bool play_sound_ = true, use_microphone_ = false, share_desktop_ = false, share_printers_ = true, share_smart_cards_ = true, share_ports_ = false;
  uint32_t asked_width_ = 0, asked_height_ = 0;   // the remote desktop size last asked for (follow_view_size())
  uint64_t clipboard_sequence_ = 0;   // the local clipboard as last passed on (or set from the server)

  // The questions the session's thread waits on (under question_mutex_).
  enum class Question : uint8_t { None, Credentials, Identity, NewPassword };
  enum class Answer : uint8_t { Waiting, Yes, No };
  mutable kernel::Mutex question_mutex_;
  Question question_ = Question::None;
  Answer answer_ = Answer::Waiting;
  bool question_shown_ = false, abandon_questions_ = false;
  network::remote::CredentialFields question_fields_ = network::remote::CredentialFields::Password;
  bool question_failed_ = false, question_changed_ = false, question_key_only_ = false;
  String question_user_, question_note_, answer_user_, answer_password_;
  uint8_t question_fingerprint_[32] = {};
  // Waking the interface's thread.
  bool events_ = false, dispatched_ = false;
};

}  // namespace desktop
