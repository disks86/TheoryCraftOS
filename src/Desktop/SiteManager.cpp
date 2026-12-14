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

#include "Desktop/SiteManager.hpp"
#include "Desktop/Format.hpp"
#include "Desktop/TransferEngine.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace desktop {

using namespace gui;

namespace {

constexpr int32_t kPad = 12, kLine = 24, kRow = 30, kCommandHeight = gui::Painter::kControlHeight, kGap = 8, kListWidth = 200, kLabelWidth = 110;

Rect2D rect(int32_t x, int32_t y, int32_t width, int32_t height) {
  return {x, y, static_cast<uint32_t>(width > 0 ? width : 0), static_cast<uint32_t>(height > 0 ? height : 0)};
}

}  // namespace

SiteManager::SiteManager(allocators::IAllocator& allocator)
    : Frame(allocator), list_(allocator), name_label_(allocator), protocol_label_(allocator), host_label_(allocator), port_label_(allocator), logon_label_(allocator),
      user_label_(allocator), remote_label_(allocator), local_label_(allocator), note_(allocator), message_(allocator), name_(allocator), host_(allocator), port_(allocator),
      user_(allocator), remote_(allocator), local_(allocator), protocol_(allocator), logon_(allocator), new_(allocator), delete_(allocator), connect_button_(allocator), ok_(allocator),
      cancel_(allocator), password_label_(allocator), key_label_(allocator), section_(allocator), proxy_label_(allocator), proxy_host_label_(allocator), proxy_port_label_(allocator),
      proxy_user_label_(allocator), proxy_password_label_(allocator), connections_label_(allocator), password_(allocator), key_(allocator), proxy_host_(allocator), proxy_port_(allocator),
      proxy_user_(allocator), proxy_password_(allocator), connections_(allocator), browse_(allocator), proxy_(allocator), active_(allocator), key_dialog_(allocator), working_(allocator),
      typed_(allocator) {
  set_title("Site Manager");
  set_minimize_enabled(false);
  set_maximize_enabled(false);
  set_resizable(false);
  set_escape_closes(true);
  set_in_taskbar(false);
  set_padding(Insets::all(kPad));

  list_.set_view_mode(ViewMode::Details);
  list_.add_column("Site", kListWidth - 24);
  list_.on_selection_changed(Handler::immediate(&call<&SiteManager::picked>, this));
  name_label_.set_text("Name:");
  protocol_label_.set_text("Protocol:");
  host_label_.set_text("Host:");
  port_label_.set_text("Port:");
  logon_label_.set_text("Sign in:");
  user_label_.set_text("User name:");
  remote_label_.set_text("Server folder:");
  local_label_.set_text("Local folder:");
  password_label_.set_text("Password:");
  key_label_.set_text("Key file:");
  section_.set_text("How the connection is made:");
  proxy_label_.set_text("Proxy:");
  proxy_host_label_.set_text("Proxy host:");
  proxy_port_label_.set_text("Proxy port:");
  proxy_user_label_.set_text("Proxy user name:");
  proxy_password_label_.set_text("Proxy password:");
  connections_label_.set_text("Connections at once:");
  active_.set_text("Active mode: the server connects back for the data (FTP)");
  browse_.set_text("Browse...");
  password_.set_password(true);
  proxy_password_.set_password(true);
  password_.set_max_length(TransferSites::kMaxSecretBytes);
  proxy_password_.set_max_length(TransferSites::kMaxSecretBytes);
  key_.set_max_length(TransferSites::kMaxFolderBytes);
  proxy_host_.set_max_length(TransferSites::kMaxHostBytes);
  proxy_user_.set_max_length(TransferSites::kMaxUserBytes);
  proxy_port_.set_max_length(5);
  connections_.set_max_length(2);
  for (uint32_t i = 0; i < kSiteProxyCount; ++i) proxy_.add_item(site_proxy_name(static_cast<SiteProxy>(i)));
  proxy_.on_selection_changed(Handler::immediate(&call<&SiteManager::form_changed>, this));
  browse_.on_click(Handler::immediate(&call<&SiteManager::browse_now>, this));
  for (uint32_t i = 0; i < kSiteProtocolCount; ++i) protocol_.add_item(site_protocol_name(static_cast<SiteProtocol>(i)));
  for (uint32_t i = 0; i < kSiteLogonCount; ++i) logon_.add_item(site_logon_name(static_cast<SiteLogon>(i)));
  name_.set_max_length(TransferSites::kMaxNameBytes);
  host_.set_max_length(TransferSites::kMaxHostBytes);
  port_.set_max_length(5);
  user_.set_max_length(TransferSites::kMaxUserBytes);
  remote_.set_max_length(TransferSites::kMaxFolderBytes);
  local_.set_max_length(TransferSites::kMaxFolderBytes);
  // (where they are fired: the form is also filled from the site, which must not come back as a change)
  name_.on_changed(Handler::immediate(&call<&SiteManager::form_changed>, this));
  protocol_.on_selection_changed(Handler::immediate(&call<&SiteManager::form_changed>, this));
  logon_.on_selection_changed(Handler::immediate(&call<&SiteManager::form_changed>, this));
  new_.set_text("New Site");
  delete_.set_text("Delete");
  connect_button_.set_text("Connect");
  ok_.set_text("OK");
  ok_.set_default(true);
  cancel_.set_text("Cancel");
  new_.on_click(Handler::immediate(&call<&SiteManager::new_now>, this));
  delete_.on_click(Handler::immediate(&call<&SiteManager::delete_now>, this));
  connect_button_.on_click(Handler::immediate(&call<&SiteManager::connect_now>, this));
  ok_.on_click(Handler::immediate(&call<&SiteManager::ok_now>, this));
  cancel_.on_click(Handler::immediate(&call<&SiteManager::cancel_now>, this));
  // (in the order Tab visits them)
  Control* const parts[] = {&list_, &new_, &delete_, &name_label_, &name_, &protocol_label_, &protocol_, &host_label_, &host_, &port_label_, &port_, &logon_label_, &logon_,
                            &user_label_, &user_, &password_label_, &password_, &key_label_, &key_, &browse_, &note_, &remote_label_, &remote_, &local_label_, &local_, &section_,
                            &proxy_label_, &proxy_, &proxy_host_label_, &proxy_host_, &proxy_port_label_, &proxy_port_, &proxy_user_label_, &proxy_user_, &proxy_password_label_,
                            &proxy_password_, &active_, &connections_label_, &connections_, &message_, &connect_button_, &ok_, &cancel_};
  for (Control* part : parts) add(part);
  update_controls();
}

void SiteManager::set_file_system(filesystem::IFileSystem* fs) {
  UiGuard lock(this);
  key_dialog_.set_file_system(fs);
  has_files_ = fs != nullptr;
  update_controls();
}

void SiteManager::browse_now() {
  UiGuard lock(this);
  if (!manager() || current_ < 0) return;
  static constexpr FileDialog::Filter kFilters[] = {{"All files", "*"}};
  const StringView start = key_.text().trimmed().empty() ? StringView(filesystem::layout::kDocuments) : key_.text().trimmed();
  static_cast<void>(key_dialog_.show(*manager(), FileDialog::Mode::Open, "Choose the Private Key", kFilters, 1, start, {&call<&SiteManager::key_picked>, this}));
}

void SiteManager::key_picked() {
  UiGuard lock(this);
  if (!key_dialog_.accepted() || current_ < 0) return;
  key_.set_text(key_dialog_.selected_path());
  if (Window* win = window()) win->set_focus(&key_);
}

bool SiteManager::show(WindowManager& manager, TransferSites& sites, Handler result) {
  UiGuard lock(&manager);
  if (showing()) return false;
  __atomic_store_n(&accepted_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&connect_, false, __ATOMIC_RELEASE);
  site_id_ = 0;
  sites_ = &sites;
  on_closed(result);
  while (working_.count()) working_.remove_at(working_.count() - 1);
  typed_.clear();
  needs_vault_ = false;
  connect_wanted_ = false;
  sites.sites(&working_);
  for (uint64_t i = 0; i < working_.count(); ++i)
    if (!typed_.push_back(Typed(allocator()))) [[unlikely]] return false;
  message_.set_text(StringView());
  current_ = -1;
  fill_list(working_.count() ? 0 : -1);
  const Rect2D area = manager.dialog_area();
  const int32_t free_w = static_cast<int32_t>(area.width) - kWidth, free_h = static_cast<int32_t>(area.height) - kHeight;
  set_bounds({area.x + (free_w > 0 ? free_w / 2 : 0), area.y + (free_h > 0 ? free_h / 3 : 0), static_cast<uint32_t>(kWidth), static_cast<uint32_t>(kHeight)});
  if (!manager.add_window(this, /*modal=*/true)) return false;
  if (Window* win = window()) {
    win->layout();
    win->set_focus(&list_);
  }
  return true;
}

void SiteManager::fill_list(int32_t choose) {
  loading_ = true;
  list_.clear_items();
  for (const Site& site : working_.view()) {
    const StringView cell = site.name.view();
    list_.add_item(&cell, 1, ItemIcon::Drive);
  }
  loading_ = false;
  current_ = -1;
  if (choose >= 0 && static_cast<uint64_t>(choose) < working_.count()) {
    loading_ = true;
    list_.select_item(choose);
    loading_ = false;
    current_ = choose;
  }
  load_form();
  update_controls();
}

void SiteManager::load_form() {
  loading_ = true;
  String number(allocator());
  if (current_ >= 0) {
    const Site& site = working_[static_cast<uint64_t>(current_)];
    name_.set_text(site.name.view());
    host_.set_text(site.host.view());
    if (site.port) number.append_uint(site.port);
    port_.set_text(number.view());
    user_.set_text(site.user.view());
    remote_.set_text(site.remote_folder.view());
    local_.set_text(site.local_folder.view());
    protocol_.set_selected_index(static_cast<int32_t>(site.protocol));
    logon_.set_selected_index(static_cast<int32_t>(site.logon));
    const Typed& typed = typed_[static_cast<uint64_t>(current_)];
    password_.set_text(typed.has_password ? typed.password.view() : StringView());
    proxy_password_.set_text(typed.has_proxy_password ? typed.proxy_password.view() : StringView());
    key_.set_text(site.key_file.view());
    proxy_.set_selected_index(static_cast<int32_t>(site.proxy));
    proxy_host_.set_text(site.proxy_host.view());
    proxy_user_.set_text(site.proxy_user.view());
    number.clear();
    if (site.proxy_port) number.append_uint(site.proxy_port);
    proxy_port_.set_text(number.view());
    number.clear();
    if (site.connections) number.append_uint(site.connections);
    connections_.set_text(number.view());
    active_.set_checked(site.active_mode);
  } else {
    TextBox* const boxes[] = {&name_, &host_, &port_, &user_, &remote_, &local_, &password_, &key_, &proxy_host_, &proxy_port_, &proxy_user_, &proxy_password_, &connections_};
    for (TextBox* box : boxes) box->set_text(StringView());
    protocol_.set_selected_index(0);
    logon_.set_selected_index(static_cast<int32_t>(SiteLogon::AskPassword));
    proxy_.set_selected_index(0);
    active_.set_checked(false);
  }
  loading_ = false;
}

bool SiteManager::store_form() {
  if (current_ < 0) return true;
  Site& site = working_[static_cast<uint64_t>(current_)];
  const int32_t protocol = protocol_.selected_index(), logon = logon_.selected_index();
  site.protocol = static_cast<SiteProtocol>(protocol >= 0 && static_cast<uint32_t>(protocol) < kSiteProtocolCount ? protocol : 0);
  site.logon = static_cast<SiteLogon>(logon >= 0 && static_cast<uint32_t>(logon) < kSiteLogonCount ? logon : 0);
  // (an IPv6 address may be typed in brackets, as addresses show it; it is kept without them)
  StringView host = host_.text().trimmed();
  if (host.size() > 2 && host.starts_with('[') && host.ends_with(']')) host = host.substr(1, host.size() - 2);
  if (!site.name.assign(name_.text().trimmed()) || !site.host.assign(host) || !site.user.assign(user_.text().trimmed()) ||
      !site.remote_folder.assign(remote_.text().trimmed()) || !site.local_folder.assign(local_.text().trimmed())) [[unlikely]] {
    message_.set_text("There is not enough memory to keep the site.");
    return false;
  }
  const StringView port = port_.text().trimmed();
  uint64_t number = 0;
  if (port.empty()) {
    site.port = 0;   // the protocol's usual one
  } else if (!port.parse_uint(&number) || number == 0 || number > 65535) {
    message_.set_text("The port must be a number from 1 to 65535, or empty for the usual one.");
    return false;
  } else {
    site.port = static_cast<uint16_t>(number);
  }
  const int32_t proxy = proxy_.selected_index();
  site.proxy = static_cast<SiteProxy>(proxy >= 0 && static_cast<uint32_t>(proxy) < kSiteProxyCount ? proxy : 0);
  site.active_mode = active_.checked();
  Typed& typed = typed_[static_cast<uint64_t>(current_)];
  if (!site.key_file.assign(key_.text().trimmed()) || !site.proxy_host.assign(proxy_host_.text().trimmed()) || !site.proxy_user.assign(proxy_user_.text().trimmed()) ||
      !typed.password.assign(password_.text()) || !typed.proxy_password.assign(proxy_password_.text())) [[unlikely]] {
    message_.set_text("There is not enough memory to keep the site.");
    return false;
  }
  typed.has_password = !typed.password.empty();
  typed.has_proxy_password = !typed.proxy_password.empty();
  const StringView proxy_port = proxy_port_.text().trimmed();
  if (proxy_port.empty()) {
    site.proxy_port = 0;
  } else if (!proxy_port.parse_uint(&number) || number == 0 || number > 65535) {
    message_.set_text("The proxy's port must be a number from 1 to 65535, or empty for the usual one.");
    return false;
  } else {
    site.proxy_port = static_cast<uint16_t>(number);
  }
  const StringView connections = connections_.text().trimmed();
  if (connections.empty()) {
    site.connections = 0;
  } else if (!connections.parse_uint(&number) || number == 0 || number > TransferSites::kMaxConnections) {
    message_.set_text("Connections at once is a number from 1 to 10, or empty to follow the settings.");
    return false;
  } else {
    site.connections = static_cast<uint8_t>(number);
  }
  return true;
}

void SiteManager::update_controls() {
  const bool chosen = current_ >= 0;
  Control* const form[] = {&name_, &host_, &port_, &remote_, &local_, &protocol_, &logon_, &name_label_, &protocol_label_, &host_label_, &port_label_, &logon_label_,
                           &remote_label_, &local_label_, &section_, &proxy_, &proxy_label_, &connections_, &connections_label_};
  for (Control* control : form) control->set_enabled(chosen);
  const int32_t index = logon_.selected_index();
  const SiteLogon logon = static_cast<SiteLogon>(index >= 0 && static_cast<uint32_t>(index) < kSiteLogonCount ? index : 0);
  // An anonymous sign-in has no user name to give; a password box is for a password that is kept; a key file for a key.
  const bool named = chosen && logon != SiteLogon::Anonymous;
  const bool saved = chosen && logon == SiteLogon::SavedPassword, keyed = chosen && logon == SiteLogon::KeyFile;
  user_.set_enabled(named);
  user_label_.set_enabled(named);
  password_.set_enabled(saved);
  password_label_.set_enabled(saved);
  key_.set_enabled(keyed);
  key_label_.set_enabled(keyed);
  browse_.set_enabled(keyed && has_files_);
  const bool proxied = chosen && proxy_.selected_index() > 0;
  Control* const proxy[] = {&proxy_host_, &proxy_host_label_, &proxy_port_, &proxy_port_label_, &proxy_user_, &proxy_user_label_, &proxy_password_, &proxy_password_label_};
  for (Control* control : proxy) control->set_enabled(proxied);
  // Active mode is FTP's, and a proxy cannot carry the server's connection back.
  active_.set_enabled(chosen && protocol_.selected_index() > 0 && !proxied);
  delete_.set_enabled(chosen);
  connect_button_.set_enabled(chosen);
  new_.set_enabled(working_.count() < TransferSites::kMaxSites);
  // What happens to the password, said where it is chosen.
  StringView note;
  if (chosen) {
    const Site& site = working_[static_cast<uint64_t>(current_)];
    const bool kept = site.id != 0 && sites_ && sites_->has_secret(site.id, SecretKind::Password);
    switch (logon) {
      case SiteLogon::Anonymous: break;
      case SiteLogon::AskPassword: note = "The password is asked for when you connect. It is not saved."; break;
      case SiteLogon::SavedPassword:
        note = kept ? StringView("A password is saved for this site. Type another one to replace it.") : StringView("The password is saved encrypted, under your master password.");
        break;
      case SiteLogon::KeyFile: note = "If the key has a passphrase, it is asked for when you connect."; break;
      case SiteLogon::Interactive: note = "The server's questions are asked when you connect."; break;
      case SiteLogon::Agent: note = "The keys in the key agent sign in. Add them with File > Key Agent."; break;
    }
  }
  if (!note_.text().equals(note)) note_.set_text(note);
}

void SiteManager::picked() {
  if (loading_) return;
  UiGuard lock(this);
  const int32_t now = list_.selected_item();
  if (now == current_) return;
  // What was typed for the site that is being left stays with it; a port that is no number is said when the sites are saved.
  if (current_ >= 0 && !store_form()) {
    loading_ = true;
    list_.select_item(current_);
    loading_ = false;
    return;
  }
  message_.set_text(StringView());
  current_ = now >= 0 && static_cast<uint64_t>(now) < working_.count() ? now : -1;
  load_form();
  update_controls();
}

void SiteManager::select_site(int32_t index) {
  UiGuard lock(this);
  list_.select_item(index);
  picked();
}

// The list shows the name as it is typed; the sign-in decides whether there is a user name.
void SiteManager::form_changed() {
  if (loading_ || current_ < 0) return;
  UiGuard lock(this);
  list_.set_item_text(static_cast<uint32_t>(current_), 0, name_.text().trimmed());
  update_controls();
}

bool SiteManager::new_site() {
  UiGuard lock(this);
  if (working_.count() >= TransferSites::kMaxSites || !store_form()) return false;
  Site site(allocator());
  // "New Site", or the first "New Site (n)" that no other site has.
  for (uint32_t number = 1;; ++number) {
    if (!(number == 1 ? site.name.assign("New Site") : TransferEngine::numbered_name("New Site", number, &site.name))) [[unlikely]] return false;
    bool taken = false;
    for (const Site& other : working_.view()) taken |= other.name.view().equals_ignore_case(site.name.view());
    if (!taken) break;
  }
  if (!typed_.push_back(Typed(allocator()))) [[unlikely]] {
    message_.set_text("There is not enough memory for another site.");
    return false;
  }
  if (!working_.push_back(util::move(site))) [[unlikely]] {
    typed_.remove_at(typed_.count() - 1);
    message_.set_text("There is not enough memory for another site.");
    return false;
  }
  message_.set_text(StringView());
  fill_list(static_cast<int32_t>(working_.count() - 1));
  if (Window* win = window()) {
    win->set_focus(&name_);
    name_.select_all();
  }
  return true;
}

bool SiteManager::delete_site() {
  UiGuard lock(this);
  if (current_ < 0) return false;
  const int32_t gone = current_;
  working_.remove_at(static_cast<uint64_t>(gone));
  typed_.remove_at(static_cast<uint64_t>(gone));
  message_.set_text("The site is gone when you choose OK. Cancel brings it back.");
  const int32_t count = static_cast<int32_t>(working_.count());
  fill_list(gone < count ? gone : count - 1);
  return true;
}

void SiteManager::complain(uint64_t index, StringView text) {
  if (static_cast<int32_t>(index) != current_) {
    loading_ = true;
    list_.select_item(static_cast<int32_t>(index));
    loading_ = false;
    current_ = static_cast<int32_t>(index);
    load_form();
    update_controls();
  }
  message_.set_text(text);
}

bool SiteManager::check(uint64_t index) {
  const Site& site = working_[index];
  if (site.name.empty()) {
    complain(index, "Give the site a name.");
    return false;
  }
  for (uint64_t other = 0; other < index; ++other)
    if (working_[other].name.view().equals_ignore_case(site.name.view())) {
      complain(index, "Two sites cannot have the same name.");
      return false;
    }
  if (!TransferSites::valid_host(site.host.view())) {
    complain(index, "The host is not a server's name or address, such as files.example.org.");
    return false;
  }
  if (!TransferSites::valid_user(site.user.view())) {
    complain(index, "The user name has characters in it that a user name cannot have.");
    return false;
  }
  if (!TransferSites::valid_folder(site.remote_folder.view()) || !TransferSites::valid_folder(site.local_folder.view())) {
    complain(index, "A folder is empty or starts with a slash, such as /home/me.");
    return false;
  }
  if (site.logon != SiteLogon::Anonymous && site.user.empty()) {
    complain(index, "Type the user name to sign in with, or choose Anonymous.");
    return false;
  }
  if (site_logon_needs_sftp(site.logon) && site.protocol != SiteProtocol::Sftp) {
    complain(index, "A key file, the key agent and the server's own questions work with SFTP only. Choose another way to sign in.");
    return false;
  }
  if (site.logon == SiteLogon::KeyFile && (site.key_file.empty() || !TransferSites::valid_key_file(site.key_file.view()))) {
    complain(index, "Choose the file that holds the private key, such as /Desktop/Documents/id_ed25519.");
    return false;
  }
  const Typed& typed = typed_[index];
  if (site.logon == SiteLogon::SavedPassword && !typed.has_password && !(site.id != 0 && sites_->has_secret(site.id, SecretKind::Password))) {
    complain(index, "Type the password to save, or choose to be asked for it.");
    return false;
  }
  if (site.proxy != SiteProxy::None) {
    if (!TransferSites::valid_host(site.proxy_host.view())) {
      complain(index, "The proxy's host is not a server's name or address, such as proxy.example.org.");
      return false;
    }
    if (!TransferSites::valid_user(site.proxy_user.view())) {
      complain(index, "The proxy's user name has characters in it that a user name cannot have.");
      return false;
    }
    if (site.active_mode) {
      complain(index, "Active mode does not work through a proxy. Turn one of them off.");
      return false;
    }
  }
  if (!TransferSites::valid(site)) {
    complain(index, "The site cannot be saved as it is.");
    return false;
  }
  return true;
}

bool SiteManager::save() {
  UiGuard lock(this);
  if (!sites_ || !store_form()) return false;
  needs_vault_ = false;
  // What is not in use is not kept: a key file's name without a key sign-in, a proxy's details without a proxy, active mode without FTP.
  for (Site& site : working_.view()) {
    if (site.logon != SiteLogon::KeyFile) site.key_file.clear();
    if (site.proxy == SiteProxy::None) {
      site.proxy_host.clear();
      site.proxy_user.clear();
      site.proxy_port = 0;
    }
    if (site.protocol == SiteProtocol::Sftp) site.active_mode = false;
  }
  for (uint64_t i = 0; i < working_.count(); ++i)
    if (!check(i)) return false;
  // Passwords go into the vault, which has to be open before anything is written.
  bool secrets = false;
  for (uint64_t i = 0; i < working_.count(); ++i) {
    const Site& site = working_[i];
    secrets |= (site.logon == SiteLogon::SavedPassword && typed_[i].has_password) || (site.proxy != SiteProxy::None && typed_[i].has_proxy_password);
  }
  if (secrets && !sites_->unlocked()) {
    needs_vault_ = true;
    message_.set_text("Your master password is needed to save the password.");
    vault_needed_(*this);
    return false;
  }
  // The saved sites that are not in the working copy any more go first (their names are then free), then the changed ones, then the new ones.
  List<Site> saved(allocator());
  sites_->sites(&saved);
  bool good = true;
  for (const Site& old : saved.view()) {
    bool kept = false;
    for (const Site& site : working_.view()) kept |= site.id == old.id;
    if (!kept) good &= sites_->remove(old.id);
  }
  for (const Site& site : working_.view())
    if (site.id) good &= sites_->update(site);
  for (Site& site : working_.view())
    if (!site.id) {
      site.id = sites_->add(site);
      good &= site.id != 0;
    }
  if (!good) [[unlikely]] {
    message_.set_text("Not every site could be saved.");
    return false;
  }
  if (!save_secrets()) {
    message_.set_text("The sites were saved, but not every password could be.");
    return false;
  }
  site_id_ = current_ >= 0 ? working_[static_cast<uint64_t>(current_)].id : 0;
  return true;
}

// The passwords of the sites that keep one; those of the sites that do not are forgotten.
bool SiteManager::save_secrets() {
  bool good = true;
  for (uint64_t i = 0; i < working_.count(); ++i) {
    const Site& site = working_[i];
    Typed& typed = typed_[i];
    if (site.logon != SiteLogon::SavedPassword) good &= sites_->forget_secret(site.id, SecretKind::Password);
    else if (typed.has_password) good &= sites_->store_secret(site.id, SecretKind::Password, typed.password.view());
    if (site.proxy == SiteProxy::None || site.proxy_user.empty()) good &= sites_->forget_secret(site.id, SecretKind::ProxyPassword);
    else if (typed.has_proxy_password) good &= sites_->store_secret(site.id, SecretKind::ProxyPassword, typed.proxy_password.view());
    if (good) {   // (they are in the vault now, and nowhere else)
      typed.password.clear();
      typed.proxy_password.clear();
      typed.has_password = typed.has_proxy_password = false;
    }
  }
  if (good) {
    loading_ = true;
    password_.set_text(StringView());
    proxy_password_.set_text(StringView());
    loading_ = false;
  }
  return good;
}

void SiteManager::save_again() {
  UiGuard lock(this);
  if (!showing() || !needs_vault_) return;
  if (connect_wanted_) connect_now();
  else ok_now();
}

void SiteManager::ok_now() {
  connect_wanted_ = false;
  if (!save()) return;
  __atomic_store_n(&accepted_, true, __ATOMIC_RELEASE);
  close();
}

void SiteManager::connect_now() {
  connect_wanted_ = true;
  if (current_ < 0 || !save()) return;
  __atomic_store_n(&accepted_, true, __ATOMIC_RELEASE);
  __atomic_store_n(&connect_, true, __ATOMIC_RELEASE);
  close();
}

void SiteManager::cancel_now() {
  __atomic_store_n(&accepted_, false, __ATOMIC_RELEASE);
  close();
}

bool SiteManager::on_key(const KeyArgs& args) {
  namespace key = hardware::key;
  if (args.usage == key::kEnter || args.usage == key::kKeypadEnter) {
    Button* const buttons[] = {&new_, &delete_, &connect_button_, &cancel_, &browse_};
    for (Button* button : buttons)
      if (button->focused()) {
        button->click();
        return true;
      }
    ok_.click();
    return true;
  }
  if (args.usage == key::kDelete && list_.focused() && current_ >= 0) {
    static_cast<void>(delete_site());
    return true;
  }
  return Frame::on_key(args);
}

void SiteManager::layout() {
  Frame::layout();
  const Rect2D area = client_rect();
  const int32_t bottom = area.y + static_cast<int32_t>(area.height), right = area.x + static_cast<int32_t>(area.width);
  const int32_t list_bottom = bottom - 2 * (kCommandHeight + kGap);
  place(list_, rect(area.x, area.y, kListWidth, list_bottom - area.y));
  const int32_t half = (kListWidth - kGap) / 2;
  place(new_, rect(area.x, list_bottom + kGap, half, kCommandHeight));
  place(delete_, rect(area.x + half + kGap, list_bottom + kGap, half, kCommandHeight));

  const int32_t form_x = area.x + kListWidth + kPad, field_x = form_x + kLabelWidth, field_w = right - field_x;
  int32_t y = area.y;
  auto row = [&](Label& label, Control& field, int32_t width) {
    place(label, rect(form_x, y, kLabelWidth, kLine));
    place(field, rect(field_x, y, width, kLine));
    y += kRow;
  };
  row(name_label_, name_, field_w);
  row(protocol_label_, protocol_, field_w);
  row(host_label_, host_, field_w);
  row(port_label_, port_, 70);
  row(logon_label_, logon_, field_w);
  row(user_label_, user_, field_w);
  row(password_label_, password_, field_w);
  const int32_t browse_w = 96;
  place(key_label_, rect(form_x, y, kLabelWidth, kLine));
  place(key_, rect(field_x, y, field_w - browse_w - kGap, kLine));
  place(browse_, rect(right - browse_w, y, browse_w, kLine));
  y += kRow;
  place(note_, rect(form_x, y, right - form_x, kLine));
  y += kLine + 4;
  row(remote_label_, remote_, field_w);
  row(local_label_, local_, field_w);
  place(section_, rect(form_x, y, right - form_x, kLine));
  y += kLine + 2;
  row(proxy_label_, proxy_, field_w);
  // (the proxy's host and port share a row, its user name and password the next)
  const int32_t half_w = (field_w - kLabelWidth - kGap) / 2;
  place(proxy_host_label_, rect(form_x, y, kLabelWidth, kLine));
  place(proxy_host_, rect(field_x, y, field_w - 70 - kLabelWidth, kLine));
  place(proxy_port_label_, rect(right - 70 - kLabelWidth + kGap, y, kLabelWidth - kGap, kLine));
  place(proxy_port_, rect(right - 70, y, 70, kLine));
  y += kRow;
  place(proxy_user_label_, rect(form_x, y, kLabelWidth, kLine));
  place(proxy_user_, rect(field_x, y, half_w, kLine));
  place(proxy_password_label_, rect(field_x + half_w + kGap, y, kLabelWidth, kLine));
  place(proxy_password_, rect(right - half_w, y, half_w, kLine));
  y += kRow;
  place(active_, rect(form_x, y, right - form_x, kLine));
  y += kRow;
  place(connections_label_, rect(form_x, y, kLabelWidth + 40, kLine));
  place(connections_, rect(field_x + 40, y, 50, kLine));
  y += kRow;
  place(message_, rect(form_x, y, right - form_x, kLine));

  const int32_t width = 96, by = bottom - kCommandHeight;
  place(connect_button_, rect(right - 3 * width - 2 * kGap, by, width, kCommandHeight));
  place(ok_, rect(right - 2 * width - kGap, by, width, kCommandHeight));
  place(cancel_, rect(right - width, by, width, kCommandHeight));
}

}  // namespace desktop
