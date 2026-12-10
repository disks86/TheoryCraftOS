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
// VPN Connections: the VPN connections the user set up, to connect, change, import and delete, and how the connection is doing (its state,
// addresses, traffic and log). It is opened from the Start menu and by clicking the padlock next to the taskbar's clock (tray_icon()),
// whose menu (tray_menu()) offers the same commands: connect to one of the connections, disconnect, a new connection, and this window.
//
// It is also where the VPN's questions are answered (IVpnPrompter): the master password of the vault, a password or key that is not
// saved, a one-time code the server asks for, and whether to trust a server nobody vouches for. The VPN's thread asks and waits; tick(),
// on the desktop's thread, shows the dialog, and the answer goes back. Disconnecting while a question is open answers it with Cancel.
//
// A single sign-on (SAML, the AnyConnect sso-v2 login) is done in a web browser window of its own: it opens at the server's login page with
// cookies and storage of its own (nothing of the user's browsing goes along, and the sign-in's cookies are thrown away afterwards), and once
// it reaches the server's final page the token cookie is read from it, the window closes, and the token goes back. Closing the window
// cancels the sign-in. Without a browser (set_sign_in_browser() not called) the VPN asks for the token instead.
#pragma once
#include "Desktop/TransferDialogs.hpp"
#include "Desktop/VpnProfileDialog.hpp"
#include "Desktop/VpnTrayIcon.hpp"
#include "Gui/Controls/ContextMenu.hpp"
#include "Gui/Controls/ToastCenter.hpp"
#include "Gui/MessageDialog.hpp"
#include "Gui/NoticeDialog.hpp"
#include "Kernel/Sync.hpp"

namespace desktop {

class WebBrowser;

class VpnConnections : public gui::Frame, public network::vpn::IVpnPrompter {
 public:
  static constexpr int32_t kWidth = 720, kHeight = 540;
  static constexpr uint32_t kMaxMenuConnections = 20;   // the tray menu lists this many; the rest are in the window
  static constexpr uint32_t kMaxImportBytes = 256 * 1024;

  explicit VpnConnections(allocators::IAllocator& allocator);
  ~VpnConnections();

  // The system's VPN (nullptr: none; the padlock is hidden and the window says so). It must outlive this window, or be set back to null.
  void set_vpn(network::vpn::IVpnControl* vpn);
  network::vpn::IVpnControl* vpn() const { return vpn_; }
  // Where its dialogs (and the VPN's questions) are shown, where Import... and Browse... read files, where problems are said, and where
  // connections coming up and going down are announced. They must outlive the window.
  void set_window_manager(gui::WindowManager* manager) { prompt_manager_ = manager; }
  void set_file_system(filesystem::IFileSystem* fs);
  void set_notices(gui::NoticeDialog* notices);
  void set_toasts(gui::ToastCenter* toasts) { toasts_ = toasts; }
  // How a single sign-on's browser window is made ready (the page loader and the rest, without the user's cookies or storage) and the time
  // of day (milliseconds since 1970) its cookies are read at. Without it a single sign-on has no browser.
  using SignInBrowserSetup = void (*)(void* context, WebBrowser& browser);
  using UnixClock = uint64_t (*)(void* context);
  void set_sign_in_browser(SignInBrowserSetup setup, UnixClock clock, void* context) {
    sign_in_setup_ = setup;
    sign_in_clock_ = clock;
    sign_in_context_ = context;
  }
  // The single sign-on's browser window (nullptr before the first one; tests).
  WebBrowser* sign_in_browser() { return sign_in_.get(); }

  // Opens the window, or brings it forward.
  bool open();
  // The desktop's tick: follows the VPN's state (the padlock, the window, the announcements) and shows a question the VPN is waiting on.
  void tick();

  // --- The commands (each is a button of the window, and most are in the menus too). False if it cannot be done now.
  bool connect_selected();
  bool connect_profile(uint32_t id);
  bool disconnect();
  bool new_connection();
  bool import_connection();
  // Reads the file at `path` into a new connection and opens its properties (Import... does this with the file chosen).
  bool import_file(StringView path);
  // Import Again: reads the selected connection's configuration file (imported_from) once more, and the files it names, and opens the
  // connection's properties with what it holds now; OK replaces the connection's settings (its name and the user's own choices stay).
  bool import_selected_again();
  bool can_import_again(uint32_t id) const;
  bool edit_selected();
  bool delete_selected();
  bool change_master_password();
  uint32_t selected_id() const;
  void select_profile(uint32_t id);

  VpnTrayIcon& tray_icon() { return icon_; }
  gui::ContextMenu& tray_menu() { return tray_menu_; }
  gui::ContextMenu& list_menu() { return list_menu_; }
  gui::ListView& list() { return list_; }
  gui::Label& status_label() { return status_value_; }
  gui::TextEditor& log_box() { return log_; }
  gui::Button& connect_button() { return connect_; }
  gui::Button& disconnect_button() { return disconnect_; }
  gui::Button& new_button() { return new_; }
  gui::Button& import_button() { return import_; }
  gui::Button& import_again_button() { return import_again_; }
  gui::Button& edit_button() { return edit_; }
  gui::Button& delete_button() { return delete_; }
  gui::Button& master_button() { return master_; }
  gui::Button& close_button() { return close_; }
  VpnProfileDialog& profile_dialog() { return profile_dialog_; }
  FormDialog& form() { return form_; }
  ServerIdentityDialog& identity_dialog() { return identity_; }
  gui::MessageDialog& ask_dialog() { return ask_; }
  FileDialog& file_dialog() { return file_dialog_; }
  // The question the VPN is waiting on (tests): whether there is one, and whether its dialog is up.
  bool question_waiting() const;

  // IVpnPrompter (on the VPN's thread: each call waits for the answer)
  bool unlock_vault(bool create) override;
  bool ask_secret(StringView connection, StringView name, String* value, bool* remember) override;
  bool ask(StringView connection, StringView title, StringView prompt, bool hidden, String* answer) override;
  bool confirm_identity(StringView connection, StringView key, const uint8_t (&fingerprint)[32], StringView description, bool changed) override;
  network::vpn::WebSignInResult web_sign_in(StringView connection, StringView title, StringView login_url, StringView final_url, StringView token_cookie,
                                            StringView error_cookie, String* value) override;
  network::vpn::WebSignInResult web_sign_in_page(StringView connection, StringView title, StringView login_url, StringView final_url, StringView marker,
                                                 String* page) override;
  network::vpn::WebSignInResult web_sign_in_response(StringView connection, StringView title, StringView login_url, StringView final_url, StringView marker,
                                                     StringView header_marker, String* page, String* headers) override;

  bool on_key(const gui::KeyArgs& args) override;
  void layout() override;
  bool close_requested() override;

 private:
  enum class Question : uint8_t { None, Unlock, Secret, Ask, Identity, WebSignIn };
  // What the form dialog is open for.
  enum class FormPurpose : uint8_t { None, Question, VaultForDialog, MasterPassword };
  struct MenuSlot {
    VpnConnections* window = nullptr;
    uint32_t profile_id = 0;
  };
  template <auto Method>
  static void call(void* self, gui::Control&) { (static_cast<VpnConnections*>(self)->*Method)(); }
  static void on_menu_connection(void* slot, gui::Control&);

  // The bridge: post a question, wait for its answer (VPN thread).
  bool post_question(Question kind);
  void show_question();
  void answer_question(bool accepted);
  void cancel_question();
  void form_checked();
  void form_closed();
  void identity_closed();
  void unlock_now();                // the form's check for the master password
  void master_now();                // the form's check for a new master password
  void reset_vault_now();           // the form's extra button: forget every secret
  void reset_answered();
  bool show_sign_in();              // the single sign-on's browser window, at the login page
  void watch_sign_in();             // (each tick) whether it reached the final page, or was closed
  void end_sign_in();               // closes it and forgets its cookies

  void refresh_list();
  void refresh_status(const network::vpn::VpnStatus& status);
  void refresh_log();
  void announce(const network::vpn::VpnStatus& status);
  void update_controls();
  void picked();
  void tray_opening();
  void list_opening();
  void open_now() { static_cast<void>(open()); }
  void connect_now() { static_cast<void>(connect_selected()); }
  void disconnect_now() { static_cast<void>(disconnect()); }
  void new_now() { static_cast<void>(new_connection()); }
  void import_now() { static_cast<void>(import_connection()); }
  void import_again_now() { static_cast<void>(import_selected_again()); }
  bool import_path(StringView path, uint32_t again_id);
  void edit_now() { static_cast<void>(edit_selected()); }
  void delete_now() { static_cast<void>(delete_selected()); }
  void master_button_now() { static_cast<void>(change_master_password()); }
  void close_now() { close(); }
  void delete_answered();
  void import_picked();
  void profile_closed();
  void vault_for_dialog();
  void say(gui::NoticeKind kind, StringView message);
  gui::WindowManager* dialogs() const { return manager() ? manager() : prompt_manager_; }

  // The window
  gui::Label list_label_, status_label_, status_value_, connection_label_, connection_value_, server_label_, server_value_, address_label_, address_value_,
      dns_label_, dns_value_, traffic_label_, traffic_value_, time_label_, time_value_, log_label_;
  gui::ListView list_;
  gui::TextEditor log_;
  gui::Button new_, import_, edit_, delete_, connect_, disconnect_, master_, close_;
  gui::Button import_again_;   // (also in the list's menu: a route that needs no secondary click)
  gui::ContextMenu list_menu_;
  gui::MenuItem *list_connect_ = nullptr, *list_disconnect_ = nullptr, *list_delete_ = nullptr, *list_properties_ = nullptr;
  gui::MenuItem* list_import_again_ = nullptr;
  // The padlock and its menu
  VpnTrayIcon icon_;
  gui::ContextMenu tray_menu_;
  MenuSlot slots_[kMaxMenuConnections];
  // Dialogs
  VpnProfileDialog profile_dialog_;
  FormDialog form_;
  ServerIdentityDialog identity_;
  gui::MessageDialog ask_;
  FileDialog file_dialog_;
  FormPurpose form_purpose_ = FormPurpose::None;
  uint32_t delete_id_ = 0;

  network::vpn::IVpnControl* vpn_ = nullptr;
  gui::WindowManager* prompt_manager_ = nullptr;
  filesystem::IFileSystem* fs_ = nullptr;
  gui::NoticeDialog* notices_ = nullptr;
  gui::ToastCenter* toasts_ = nullptr;
  List<uint32_t> ids_;                 // the profiles, in the order of the list
  uint64_t shown_profiles_ = ~0ull, shown_status_ = ~0ull, shown_log_ = 0;
  network::vpn::VpnState announced_ = network::vpn::VpnState::Disconnected;
  uint32_t announced_profile_ = 0;
  uint64_t shown_second_ = ~0ull;      // (the connection's time changes every second)

  // The question the VPN's thread is waiting on (under prompt_lock_).
  mutable kernel::Mutex prompt_lock_;
  kernel::ConditionVariable prompt_cv_;
  Question question_ = Question::None;
  bool question_shown_ = false, answered_ = false, answer_accepted_ = false, answer_remember_ = false, closing_ = false;
  bool q_create_ = false, q_hidden_ = false, q_changed_ = false;
  String q_connection_, q_name_, q_title_, q_prompt_, q_key_, q_description_, answer_;
  uint8_t q_fingerprint_[32] = {};
  // The single sign-on: where it starts and ends, the cookies that carry its token and its error, and how it went.
  String q_login_, q_final_, q_token_cookie_, q_error_cookie_;
  bool q_page_ = false;   // web_sign_in_page(): the answer is the final page's source, which must hold q_token_cookie_ (the marker)
  // web_sign_in_response(): a response header of this name also marks the final page (else ""), and that response's header lines are
  // given back too (answer_headers_)
  String q_header_marker_, answer_headers_;
  network::vpn::WebSignInResult web_result_ = network::vpn::WebSignInResult::Cancelled;
  network::vpn::WebSignInResult start_web_sign_in(StringView connection, StringView title, StringView login_url, StringView final_url,
                                                  StringView token, StringView error_cookie, bool page, String* value,
                                                  StringView header_marker = StringView(), String* headers = nullptr);
  SignInBrowserSetup sign_in_setup_ = nullptr;
  UnixClock sign_in_clock_ = nullptr;
  void* sign_in_context_ = nullptr;
  UniquePointer<WebBrowser> sign_in_;   // made on the desktop's thread the first time, kept for the next sign-in
  bool sign_in_open_ = false;           // its window is showing the waiting question's sign-in
};

}  // namespace desktop
