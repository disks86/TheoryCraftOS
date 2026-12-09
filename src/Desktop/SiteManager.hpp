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

// The Site Manager of the File Transfer application: the servers the user has given names to (TransferSites), to change and to connect to.
//
// The sites are on the left; the form on the right is the one chosen. Everything is done to a working copy: OK and Connect save it,
// Cancel (and Escape, and the close button) leaves the saved sites exactly as they were - so a site deleted by mistake is back after Cancel.
// A password is never part of a site: the server asks for it when the connection is made.
#pragma once
#include "Desktop/FileDialog.hpp"
#include "Desktop/TransferSites.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/CheckBox.hpp"
#include "Gui/Controls/DropDown.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/ListView.hpp"
#include "Gui/Controls/TextBox.hpp"
#include "Gui/Windows/Frame.hpp"
#include "Gui/Windows/WindowManager.hpp"

namespace desktop {

class SiteManager : public gui::Frame {
 public:
  static constexpr int32_t kWidth = 720, kHeight = 640;

  explicit SiteManager(allocators::IAllocator& allocator);

  // Opens it modally with the sites of `sites` (which must stay until it has closed). `result` runs when it is gone.
  bool show(gui::WindowManager& manager, TransferSites& sites, gui::Handler result);
  bool showing() const { return manager() != nullptr; }
  // How it was closed: with OK or Connect (the sites were saved), and whether with Connect - site_id() is then the site to connect to.
  bool accepted() const { return __atomic_load_n(&accepted_, __ATOMIC_ACQUIRE); }
  bool connect_requested() const { return __atomic_load_n(&connect_, __ATOMIC_ACQUIRE); }
  uint32_t site_id() const { return site_id_; }
  // Where "Browse..." looks for a key file (nullptr: the button is disabled), and where its problems are shown. Both must outlive this window.
  void set_file_system(filesystem::IFileSystem* fs);
  void set_notices(gui::NoticeDialog* notices) { key_dialog_.set_notices(notices); }
  void set_clock(const uint64_t* now_us) { key_dialog_.set_clock(now_us); list_.set_clock(now_us); }
  // Passwords are kept in the vault of the sites, which must be open for that. When save() finds it closed it keeps the window open, sets
  // needs_vault(), and runs this handler: whoever listens opens the vault (asks for the master password) and then calls save_again().
  void on_vault_needed(gui::Handler handler) { vault_needed_ = handler; }
  bool needs_vault() const { return needs_vault_; }
  // Goes on with the OK or Connect that waited for the vault.
  void save_again();

  // The buttons. new_site() adds a site with a name of its own and chooses it; delete_site() takes the chosen one away; save() checks the
  // sites and writes them (false, with the reason in message(), if one is not right or could not be written).
  bool new_site();
  bool delete_site();
  bool save();
  void select_site(int32_t index);
  uint32_t site_count() const { return static_cast<uint32_t>(working_.count()); }
  StringView message() const { return message_.text(); }

  gui::ListView& list() { return list_; }
  gui::TextBox& name_box() { return name_; }
  gui::TextBox& host_box() { return host_; }
  gui::TextBox& port_box() { return port_; }
  gui::TextBox& user_box() { return user_; }
  gui::TextBox& remote_box() { return remote_; }
  gui::TextBox& local_box() { return local_; }
  gui::DropDown& protocol_box() { return protocol_; }
  gui::DropDown& logon_box() { return logon_; }
  gui::Button& new_button() { return new_; }
  gui::Button& delete_button() { return delete_; }
  gui::Button& connect_button() { return connect_button_; }
  gui::Button& ok_button() { return ok_; }
  gui::Button& cancel_button() { return cancel_; }
  gui::TextBox& password_box() { return password_; }
  gui::TextBox& key_box() { return key_; }
  gui::Button& browse_button() { return browse_; }
  gui::DropDown& proxy_box() { return proxy_; }
  gui::TextBox& proxy_host_box() { return proxy_host_; }
  gui::TextBox& proxy_port_box() { return proxy_port_; }
  gui::TextBox& proxy_user_box() { return proxy_user_; }
  gui::TextBox& proxy_password_box() { return proxy_password_; }
  gui::CheckBox& active_box() { return active_; }
  gui::TextBox& connections_box() { return connections_; }
  gui::Label& note_label() { return note_; }
  FileDialog& key_dialog() { return key_dialog_; }

  bool on_key(const gui::KeyArgs& args) override;
  void layout() override;

 private:
  template <auto Method>
  static void call(void* self, gui::Control&) { (static_cast<SiteManager*>(self)->*Method)(); }
  void picked();
  void form_changed();
  void new_now() { static_cast<void>(new_site()); }
  void delete_now() { static_cast<void>(delete_site()); }
  void ok_now();
  void connect_now();
  void cancel_now();
  void load_form();              // the chosen site into the form
  bool store_form();             // the form into the chosen site; false (with message()) if the port is not a number
  void update_controls();
  void fill_list(int32_t choose);
  bool check(uint64_t index);    // one working site; false with message()
  void complain(uint64_t index, StringView text);
  void browse_now();
  void key_picked();
  // What was typed into the password boxes of a site, until the sites are saved.
  struct Typed {
    explicit Typed(allocators::IAllocator& allocator) : password(allocator), proxy_password(allocator) {}
    String password, proxy_password;
    bool has_password = false, has_proxy_password = false;
  };
  bool save_secrets();

  gui::ListView list_;
  gui::Label name_label_, protocol_label_, host_label_, port_label_, logon_label_, user_label_, remote_label_, local_label_, note_, message_;
  gui::TextBox name_, host_, port_, user_, remote_, local_;
  gui::DropDown protocol_, logon_;
  gui::Button new_, delete_, connect_button_, ok_, cancel_;
  gui::Label password_label_, key_label_, section_, proxy_label_, proxy_host_label_, proxy_port_label_, proxy_user_label_, proxy_password_label_, connections_label_;
  gui::TextBox password_, key_, proxy_host_, proxy_port_, proxy_user_, proxy_password_, connections_;
  gui::Button browse_;
  gui::DropDown proxy_;
  gui::CheckBox active_;
  FileDialog key_dialog_;
  List<Typed> typed_;            // beside working_
  gui::Handler vault_needed_;
  bool needs_vault_ = false, connect_wanted_ = false, has_files_ = false;
  TransferSites* sites_ = nullptr;
  List<Site> working_;           // in the order of the list
  int32_t current_ = -1;         // the site in the form
  uint32_t site_id_ = 0;
  bool loading_ = false;         // the form is being filled: its change handlers do nothing
  bool accepted_ = false, connect_ = false;
};

}  // namespace desktop
