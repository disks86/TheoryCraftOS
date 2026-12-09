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
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace desktop {

using namespace gui;

namespace {

constexpr int32_t kPad = 12, kLine = 24, kRow = 30, kButtonHeight = 26, kGap = 8, kListWidth = 200, kLabelWidth = 110;

Rect2D rect(int32_t x, int32_t y, int32_t width, int32_t height) {
  return {x, y, static_cast<uint32_t>(width > 0 ? width : 0), static_cast<uint32_t>(height > 0 ? height : 0)};
}

}  // namespace

SiteManager::SiteManager(allocators::IAllocator& allocator)
    : Frame(allocator), list_(allocator), name_label_(allocator), protocol_label_(allocator), host_label_(allocator), port_label_(allocator), logon_label_(allocator),
      user_label_(allocator), remote_label_(allocator), local_label_(allocator), note_(allocator), message_(allocator), name_(allocator), host_(allocator), port_(allocator),
      user_(allocator), remote_(allocator), local_(allocator), protocol_(allocator), logon_(allocator), new_(allocator), delete_(allocator), connect_button_(allocator), ok_(allocator),
      cancel_(allocator), working_(allocator) {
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
  note_.set_text("Passwords are not saved. The server asks for one when you connect.");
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
                            &user_label_, &user_, &remote_label_, &remote_, &local_label_, &local_, &note_, &message_, &connect_button_, &ok_, &cancel_};
  for (Control* part : parts) add(part);
  update_controls();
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
  sites.sites(&working_);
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
  } else {
    TextBox* const boxes[] = {&name_, &host_, &port_, &user_, &remote_, &local_};
    for (TextBox* box : boxes) box->set_text(StringView());
    protocol_.set_selected_index(0);
    logon_.set_selected_index(static_cast<int32_t>(SiteLogon::AskPassword));
  }
  loading_ = false;
}

bool SiteManager::store_form() {
  if (current_ < 0) return true;
  Site& site = working_[static_cast<uint64_t>(current_)];
  const int32_t protocol = protocol_.selected_index(), logon = logon_.selected_index();
  site.protocol = static_cast<SiteProtocol>(protocol >= 0 && static_cast<uint32_t>(protocol) < kSiteProtocolCount ? protocol : 0);
  site.logon = static_cast<SiteLogon>(logon >= 0 && static_cast<uint32_t>(logon) < kSiteLogonCount ? logon : 0);
  if (!site.name.assign(name_.text().trimmed()) || !site.host.assign(host_.text().trimmed()) || !site.user.assign(user_.text().trimmed()) ||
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
  return true;
}

void SiteManager::update_controls() {
  const bool chosen = current_ >= 0;
  Control* const form[] = {&name_, &host_, &port_, &remote_, &local_, &protocol_, &logon_, &name_label_, &protocol_label_, &host_label_, &port_label_, &logon_label_,
                           &remote_label_, &local_label_};
  for (Control* control : form) control->set_enabled(chosen);
  // An anonymous sign-in has no user name to give.
  const bool named = chosen && logon_.selected_index() == static_cast<int32_t>(SiteLogon::AskPassword);
  user_.set_enabled(named);
  user_label_.set_enabled(named);
  delete_.set_enabled(chosen);
  connect_button_.set_enabled(chosen);
  new_.set_enabled(working_.count() < TransferSites::kMaxSites);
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
  if (!working_.push_back(util::move(site))) [[unlikely]] {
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
  if (!TransferSites::valid(site)) {
    complain(index, "The site cannot be saved as it is.");
    return false;
  }
  return true;
}

bool SiteManager::save() {
  UiGuard lock(this);
  if (!sites_ || !store_form()) return false;
  for (uint64_t i = 0; i < working_.count(); ++i)
    if (!check(i)) return false;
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
  site_id_ = current_ >= 0 ? working_[static_cast<uint64_t>(current_)].id : 0;
  return true;
}

void SiteManager::ok_now() {
  if (!save()) return;
  __atomic_store_n(&accepted_, true, __ATOMIC_RELEASE);
  close();
}

void SiteManager::connect_now() {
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
    Button* const buttons[] = {&new_, &delete_, &connect_button_, &cancel_};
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
  const int32_t list_bottom = bottom - 2 * (kButtonHeight + kGap);
  place(list_, rect(area.x, area.y, kListWidth, list_bottom - area.y));
  const int32_t half = (kListWidth - kGap) / 2;
  place(new_, rect(area.x, list_bottom + kGap, half, kButtonHeight));
  place(delete_, rect(area.x + half + kGap, list_bottom + kGap, half, kButtonHeight));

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
  row(remote_label_, remote_, field_w);
  row(local_label_, local_, field_w);
  place(note_, rect(form_x, y, right - form_x, kLine));
  y += kLine;
  place(message_, rect(form_x, y, right - form_x, kLine));

  const int32_t width = 96, by = bottom - kButtonHeight;
  place(connect_button_, rect(right - 3 * width - 2 * kGap, by, width, kButtonHeight));
  place(ok_, rect(right - 2 * width - kGap, by, width, kButtonHeight));
  place(cancel_, rect(right - width, by, width, kButtonHeight));
}

}  // namespace desktop
