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
// (included by tests/UiGuideTest.cpp)
// VPN (docs/Vpn.md) against the interface guidelines: the padlock next to the clock (a click shows the window, a secondary click its menu,
// a tooltip says what it shows: 16), its menu, the VPN Connections window (keyboard, Properties last, a delete that asks with Cancel the
// default: 6.3, 8.4, 11.2), and the bridge that shows the VPN thread's questions on the desktop's thread.
#include <thread>
#include "Desktop/Desktop.hpp"
#include "Desktop/WebBrowser.hpp"
#include "Network/Vpn/VpnControl.hpp"

namespace {

namespace nv = network::vpn;

// The pages of a single sign-on: the identity provider's login page goes on to the VPN server's final page, whose script sets the token
// cookie (or, for the user "refused", the error cookie).
struct SignInLoader final : browser::IPageLoader {
  int asked = 0;
  bool fetch(StringView address, browser::PageResult* r) override {
    ++asked;
    const std::string key(address.data(), address.size());
    r->status = 200;
    r->content_type.assign("text/html");
    std::string html = "<title>Sign in</title><p>Sign in to Example</p>";
    if (key == "https://idp.test/login?ok") {
      r->final_address.assign("https://vpn.test/+CSCOE+/saml_ac_login.html");
      html = "<title>Done</title><script>document.cookie = 'acSamlv2Token=T0KEN42; path=/'</script><p>signed in</p>";
    } else if (key == "https://idp.test/login?refused") {
      r->final_address.assign("https://vpn.test/+CSCOE+/saml_ac_login.html");
      html = "<title>Done</title><script>document.cookie = 'acSamlv2Error=locked; path=/'</script><p>no</p>";
    } else {
      r->final_address.assign(address);
    }
    r->body.append(ConstByteView(reinterpret_cast<const uint8_t*>(html.data()), html.size()));
    return true;
  }
  // A GlobalProtect gateway's final page: the result in the response's headers ("gp") or only in an HTML comment ("gp-page").
  bool exchange(const browser::NetRequest& request, browser::NetResponse* response) override {
    const bool gp = request.url.equals("https://idp.test/login?gp"), gp_page = request.url.equals("https://idp.test/login?gp-page");
    if (!gp && !gp_page) return browser::IPageLoader::exchange(request, response);
    ++asked;
    response->status = 200;
    response->url.assign("https://gp.test/SAML20/SP/ACS");
    response->headers.assign("Content-Type: text/html\r\n");
    if (gp) response->headers.append("saml-auth-status: 1\r\nsaml-username: alice\r\nprelogin-cookie: PLC-9\r\n");
    const std::string html = gp ? "<title>Done</title><p>Login Successful!</p>"
                                : "<title>Done</title><!-- <saml-auth-status>1</saml-auth-status><prelogin-cookie>PLC-8</prelogin-cookie> --><p>ok</p>";
    response->body.clear();
    return response->body.append(ConstByteView(reinterpret_cast<const uint8_t*>(html.data()), html.size()));
  }
};

// A VPN whose connections are kept in a list and whose state the test sets.
class FakeVpn final : public nv::IVpnControl {
 public:
  explicit FakeVpn(allocators::IAllocator& a) : a_(a), profiles_(a) {}
  uint32_t add(const char* name, nv::VpnProtocol protocol) {
    nv::VpnProfile p(a_);
    static_cast<void>(p.name.assign(name));
    static_cast<void>(p.server.assign("vpn.example.com"));
    p.protocol = protocol;
    return add_profile(p, nullptr);
  }
  void set_state(nv::VpnState state, uint32_t id) {
    status_.state = state;
    status_.profile_id = id;
    status_.profile_name[0] = 0;
    if (nv::VpnProfile* p = find(id)) {
      const StringView n = p->name.view();
      for (uint64_t i = 0; i < n.size() && i < nv::VpnProfile::kMaxNameBytes; ++i) status_.profile_name[i] = n[i], status_.profile_name[i + 1] = 0;
      status_.protocol = p->protocol;
    }
    ++status_version_;
  }
  bool connect(uint32_t id) override {
    last_connect = id;
    set_state(nv::VpnState::Connecting, id);
    return true;
  }
  void disconnect() override {
    ++disconnects;
    set_state(nv::VpnState::Disconnected, 0);
  }
  nv::VpnStatus status() const override { return status_; }
  uint64_t status_version() const override { return status_version_; }
  void log_lines(List<String>* out) const override {
    out->clear();
    String line(a_);
    static_cast<void>(line.assign("Connecting to vpn.example.com"));
    static_cast<void>(out->push_back(static_cast<String&&>(line)));
  }
  void set_prompter(nv::IVpnPrompter* p) override { prompter = p; }
  uint64_t profiles_version() const override { return profiles_version_; }
  void profile_ids(List<uint32_t>* out) const override {
    out->clear();
    for (const UniquePointer<nv::VpnProfile>& p : profiles_.view()) static_cast<void>(out->push_back(p->id));
  }
  bool profile_summary(uint32_t id, String* name, nv::VpnProtocol* protocol) const override {
    const nv::VpnProfile* p = find(id);
    if (!p) return false;
    *protocol = p->protocol;
    return name->assign(p->name.view());
  }
  bool get_profile(uint32_t id, nv::VpnProfile* out) const override {
    const nv::VpnProfile* p = find(id);
    return p && out->assign(*p);
  }
  uint32_t add_profile(const nv::VpnProfile& profile, const char** why) override {
    UniquePointer<nv::VpnProfile> p = UniquePointer<nv::VpnProfile>::make(a_, a_);
    if (!p || !p->assign(profile)) return 0;
    p->id = next_id_++;
    const uint32_t id = p->id;
    if (!profiles_.push_back(static_cast<UniquePointer<nv::VpnProfile>&&>(p))) return 0;
    ++profiles_version_;
    if (why) *why = nullptr;
    return id;
  }
  bool update_profile(const nv::VpnProfile& profile, const char**) override {
    nv::VpnProfile* p = find(profile.id);
    if (!p || !p->assign(profile)) return false;
    ++profiles_version_;
    return true;
  }
  bool remove_profile(uint32_t id) override {
    for (uint64_t i = 0; i < profiles_.count(); ++i)
      if (profiles_[i]->id == id) {
        static_cast<void>(profiles_.remove_at(i));
        ++profiles_version_;
        return true;
      }
    return false;
  }
  bool unique_profile_name(StringView base, String* out) const override { return out->assign(base); }
  bool vault_has_master() const override { return master; }
  bool vault_unlocked() const override { return unlocked; }
  bool vault_unlock(StringView m) override { return unlocked = master && m.equals("sesame"); }
  bool vault_set_master(StringView current, StringView fresh) override {
    if (master && !current.equals("sesame")) return false;
    master = unlocked = !fresh.empty();
    return master;
  }
  void vault_lock() override { unlocked = false; }
  bool vault_reset() override {
    master = unlocked = false;
    return true;
  }
  bool has_secret(uint32_t, StringView) const override { return false; }
  bool store_secret(uint32_t, StringView, StringView) override { return unlocked; }
  bool forget_secret(uint32_t, StringView) override { return true; }
  // (with importing: an OpenVPN profile whose server is the file's text, and its kill switch off; what it was given is counted)
  bool import_profile(StringView path, StringView text, const nv::IVpnImportFiles*, nv::VpnProfile* out, List<nv::VpnImportedSecret>*, String* why,
                      String*) const override {
    if (!importing) return why->assign("Not in this test.") && false;
    ++imports;
    last_import_path.assign(path.data(), path.size());
    out->protocol = nv::VpnProtocol::OpenVpn;
    return out->name.assign("From the file") && out->server.assign(text.trimmed()) && out->settings.set(nv::keys::kKillSwitch, "0");
  }
  bool importing = false;
  mutable int imports = 0;
  mutable std::string last_import_path;
  bool generate_key_pair(nv::VpnProtocol, String*, String*) const override { return false; }
  bool public_key(nv::VpnProtocol, StringView, String*) const override { return false; }

  uint32_t last_connect = 0, disconnects = 0;
  bool master = false, unlocked = false;
  nv::IVpnPrompter* prompter = nullptr;

 private:
  nv::VpnProfile* find(uint32_t id) const {
    for (const UniquePointer<nv::VpnProfile>& p : profiles_.view())
      if (p->id == id) return p.get();
    return nullptr;
  }
  allocators::IAllocator& a_;
  List<UniquePointer<nv::VpnProfile>> profiles_;
  nv::VpnStatus status_;
  uint64_t status_version_ = 1, profiles_version_ = 1;
  uint32_t next_id_ = 1;
};

std::string vpn_cell(gui::ListView& list, uint32_t item, uint32_t column, allocators::IAllocator& a) {
  String text(a);
  if (!list.item_text(item, column, &text)) return std::string();
  return std::string(text.data(), text.size());
}

}  // namespace

static void ui_guide_vpn() {
  TestAllocator a;
  {
    Screen screen(a, 1024, 768);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    Window& w = d.window();
    desktop::VpnConnections& vc = d.vpn_connections();
    desktop::VpnTrayIcon& padlock = vc.tray_icon();
    // Without a VPN there is no padlock; the Start menu still opens the window, which says there are no connections.
    CHECK(!padlock.visible());
    Menu& start = d.start_button().menu();
    CHECK(shell_menu_index(start, "VPN Connections") >= 0);   // (it opens a window and asks nothing: no ellipsis)
    FakeVpn vpn(a);
    const uint32_t office = vpn.add("Office", nv::VpnProtocol::WireGuard);
    const uint32_t home = vpn.add("Home", nv::VpnProtocol::OpenVpn);
    d.set_vpn(&vpn);
    CHECK(vpn.prompter == &vc);
    CHECK(padlock.visible() && padlock.bounds().width > 0);
    // Next to the clock: right beside it, left of it.
    CHECK(padlock.bounds().x + static_cast<int32_t>(padlock.bounds().width) <= d.clock().bounds().x);
    CHECK(padlock.look() == desktop::VpnTrayIcon::Look::Unlocked && padlock.hint().equals("VPN: not connected"));

    // Connected: the padlock closes and the tooltip names the connection; a toast says so.
    const uint32_t toasts = d.toasts().count();
    vpn.set_state(nv::VpnState::Connected, office);
    vc.tick();
    CHECK(padlock.look() == desktop::VpnTrayIcon::Look::Locked);
    CHECK(padlock.hint().equals("VPN: connected to Office"));
    CHECK(d.toasts().count() == toasts + 1);
    vpn.set_state(nv::VpnState::Reconnecting, office);
    vc.tick();
    CHECK(padlock.look() == desktop::VpnTrayIcon::Look::Connecting);
    // Inside the corporate network without a tunnel: a house, not a lock; the tooltip and a toast say so.
    const uint32_t toasts_inside = d.toasts().count();
    vpn.set_state(nv::VpnState::Inside, office);
    vc.tick();
    CHECK(padlock.look() == desktop::VpnTrayIcon::Look::Inside);
    CHECK(padlock.hint().equals("VPN: inside the corporate network (Office). No tunnel is needed."));
    CHECK(d.toasts().count() == toasts_inside + 1);
    vpn.set_state(nv::VpnState::Disconnected, 0);
    vc.tick();
    CHECK(padlock.look() == desktop::VpnTrayIcon::Look::Unlocked);

    // The secondary click: every connection, Disconnect (disabled: nothing to end), New VPN Connection..., and the window last.
    right_click(w, center(padlock).x, center(padlock).y);
    Menu& menu = vc.tray_menu().menu();
    CHECK(w.popup() != nullptr);
    CHECK(shell_menu_index(menu, "Office") == 0 && shell_menu_index(menu, "Home") == 1);
    const int32_t disconnect = shell_menu_index(menu, "Disconnect");
    CHECK(disconnect > 1 && !menu.item(static_cast<uint32_t>(disconnect))->enabled());
    CHECK(shell_menu_index(menu, "New VPN Connection...") >= 0);
    CHECK(shell_menu_index(menu, "VPN Connections") == static_cast<int32_t>(menu.item_count()) - 1);
    CHECK(click_popup_item(w, &menu, "Home"));
    CHECK(vpn.last_connect == home);
    vc.tick();
    // Now the one in use is checked, and Disconnect ends it.
    right_click(w, center(padlock).x, center(padlock).y);
    CHECK(menu.item(static_cast<uint32_t>(shell_menu_index(menu, "Home")))->checked() && !menu.item(static_cast<uint32_t>(shell_menu_index(menu, "Office")))->checked());
    CHECK(click_popup_item(w, &menu, "Disconnect"));
    CHECK(vpn.disconnects == 1);
    vc.tick();

    // A click on the padlock opens the window; from the keyboard too (it takes the focus, and Space clicks it).
    click_center(w, padlock);
    CHECK(vc.manager() != nullptr && d.windows().active() == &vc);
    CHECK(vc.list().item_count() == 2 && vpn_cell(vc.list(), 0, 0, a) == "Office" && vpn_cell(vc.list(), 1, 1, a) == "OpenVPN");
    vc.close();
    CHECK(vc.manager() == nullptr);
    w.set_focus(&padlock);
    press(w, key::kSpace);
    CHECK(vc.manager() != nullptr);

    // The list: the arrow keys choose, Enter connects; Connect is disabled for the connection already in use.
    w.set_focus(&vc.list());
    vc.list().select_item(0);
    press(w, key::kDown);
    CHECK(vc.selected_id() == home);
    press(w, key::kEnter);
    CHECK(vpn.last_connect == home);
    vc.tick();
    CHECK(!vc.connect_button().enabled() && vc.disconnect_button().enabled());
    CHECK(vpn_cell(vc.list(), 1, 2, a) == "Connecting...");
    // The list's menu: Properties last.
    Menu& list_menu = vc.list_menu().menu();
    CHECK(list_menu.item(list_menu.item_count() - 1)->text.view().equals("Properties"));
    vc.disconnect_button().click();
    vc.tick();

    // Delete asks first; Cancel is the default (Enter does not delete), and Delete removes it.
    w.set_focus(&vc.list());
    vc.select_profile(office);
    press(w, key::kDelete);
    CHECK(vc.ask_dialog().showing());
    press(w, key::kEnter);
    CHECK(!vc.ask_dialog().showing());
    vc.tick();
    CHECK(vc.list().item_count() == 2);
    vc.select_profile(office);
    CHECK(vc.delete_selected() && vc.ask_dialog().showing());
    vc.ask_dialog().accept_button().click();
    vc.tick();
    CHECK(vc.list().item_count() == 1 && vpn_cell(vc.list(), 0, 0, a) == "Home");

    // Import Again: offered for a connection imported from a file (its path kept), which is read again; the properties open with the
    // connection's own name, and the user's choices the file does not make stay. Escape keeps the connection as it was.
    {
      filesystem::RamFileSystem fs(a);
      CHECK(fs.create_directory("/Desktop") == filesystem::Status::Ok && fs.create_directory("/Desktop/Downloads") == filesystem::Status::Ok);
      const auto write = [&](const char* text) {
        UniquePointer<filesystem::IFile> file;
        uint64_t written = 0;
        return fs.open_file("/Desktop/Downloads/office.ovpn", filesystem::OpenMode::CreateTruncate, &file) == filesystem::Status::Ok &&
               file->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(text), std::strlen(text)), &written) == filesystem::Status::Ok;
      };
      CHECK(write("vpn1.example.com"));
      vc.set_file_system(&fs);
      vpn.importing = true;
      Menu& again_menu = vc.list_menu().menu();
      const auto again_item = [&]() -> MenuItem* {
        const int32_t index = shell_menu_index(again_menu, "Import Again...");
        return index >= 0 ? again_menu.item(static_cast<uint32_t>(index)) : nullptr;
      };
      CHECK(again_item() != nullptr && shell_menu_index(again_menu, "Import Again...") == shell_menu_index(again_menu, "Import...") + 1);
      vc.select_profile(home);
      CHECK(vc.list_menu().show(w, 10, 10, true));
      CHECK(!again_item()->enabled() && !vc.import_again_button().enabled());   // (Home was not imported)
      press(w, key::kEscape);
      CHECK(vc.import_file("/Desktop/Downloads/office.ovpn") && vc.profile_dialog().showing());
      vc.profile_dialog().ok_button().click();
      vc.tick();
      CHECK(!vc.profile_dialog().showing() && vc.list().item_count() == 2);
      const uint32_t imported = vc.selected_id();
      nv::VpnProfile p(a);
      CHECK(imported != 0 && imported != home && vpn.get_profile(imported, &p) && p.settings.get(nv::keys::kImportedFrom).equals("/Desktop/Downloads/office.ovpn"));
      // the user renames it and turns the kill switch on; the file changes
      CHECK(p.name.assign("My Office") && p.settings.set(nv::keys::kKillSwitch, "1") && p.settings.set(nv::keys::kAutoConnect, "1"));
      CHECK(vpn.update_profile(p, nullptr));
      CHECK(write("vpn2.example.com"));
      vc.select_profile(imported);
      CHECK(vc.list_menu().show(w, 10, 10, true));
      CHECK(again_item()->enabled() && vc.import_again_button().enabled());
      press(w, key::kEscape);
      vc.import_again_button().click();   // (the button: a route without the secondary click)
      CHECK(vc.profile_dialog().showing() && vpn.imports == 2);
      press(w, key::kEscape);
      CHECK(!vc.profile_dialog().showing());
      CHECK(vpn.get_profile(imported, &p) && p.server.view().equals("vpn1.example.com"));   // (Escape: nothing changed)
      CHECK(vc.import_selected_again() && vc.profile_dialog().showing());
      vc.profile_dialog().ok_button().click();
      vc.tick();
      CHECK(vc.list().item_count() == 2 && vpn.get_profile(imported, &p));
      CHECK(p.server.view().equals("vpn2.example.com") && p.name.view().equals("My Office"));
      CHECK(p.settings.get(nv::keys::kKillSwitch).equals("0") && p.settings.get(nv::keys::kAutoConnect).equals("1"));   // (the file's kill switch wins)
      // a file that has gone: said, and nothing opens
      CHECK(fs.remove("/Desktop/Downloads/office.ovpn") == filesystem::Status::Ok);
      CHECK(!vc.import_selected_again() && !vc.profile_dialog().showing());
      vpn.importing = false;
      CHECK(vpn.remove_profile(imported));
      vc.set_file_system(nullptr);
      vc.tick();
    }

    // New...: the properties dialog opens; Escape closes it and nothing is added.
    vc.new_button().click();
    CHECK(vc.profile_dialog().showing());
    press(w, key::kEscape);
    CHECK(!vc.profile_dialog().showing() && vc.list().item_count() == 1);

    // --- The VPN thread's questions are shown on the desktop's thread and answered there.
    // A password that is not saved: the thread waits; the dialog names the connection; "Save and Connect" also keeps it.
    {
      String answer(a);
      bool remember = false, got = false;
      std::thread vpn_thread([&] { got = vc.ask_secret("Home", "password", &answer, &remember); });
      for (int i = 0; i < 500 && !vc.question_waiting(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
      CHECK(vc.question_waiting());
      vc.tick();
      CHECK(vc.form().showing() && vc.form().heading_label().text().equals("Connecting to Home"));
      CHECK(vc.form().box(0).password());
      w.set_focus(&vc.form().box(0));
      type_text(w, "hunter2");
      vc.form().extra_button().click();
      vpn_thread.join();
      CHECK(got && remember && answer.view().equals("hunter2"));
      CHECK(!vc.form().showing());
    }
    // Cancel answers no.
    {
      String answer(a);
      bool got = true;
      std::thread vpn_thread([&] { got = vc.ask("Home", "Sign In", "Type the code from your phone.", false, &answer); });
      for (int i = 0; i < 500 && !vc.question_waiting(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
      vc.tick();
      CHECK(vc.form().showing() && vc.form().note_label().text().equals("Type the code from your phone."));
      press(w, key::kEscape);
      vpn_thread.join();
      CHECK(!got);
    }
    // The master password: a wrong one is refused in the dialog, the right one opens the vault and answers yes.
    {
      vpn.master = true;
      bool got = false;
      std::thread vpn_thread([&] { got = vc.unlock_vault(false); });
      for (int i = 0; i < 500 && !vc.question_waiting(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
      vc.tick();
      CHECK(vc.form().showing() && vc.form().row_count() == 1);
      w.set_focus(&vc.form().box(0));
      type_text(w, "wrong");
      press(w, key::kEnter);
      CHECK(vc.form().showing() && !vc.form().message_label().text().empty());
      vc.form().box(0).set_text("sesame");
      press(w, key::kEnter);
      vpn_thread.join();
      CHECK(got && vpn.unlocked);
    }
    // Disconnecting while a question is open answers it with Cancel and closes its dialog.
    {
      String answer(a);
      bool remember = false, got = true;
      std::thread vpn_thread([&] { got = vc.ask_secret("Home", "psk", &answer, &remember); });
      for (int i = 0; i < 500 && !vc.question_waiting(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
      vc.tick();
      CHECK(vc.form().showing());
      CHECK(vc.disconnect());
      vpn_thread.join();
      CHECK(!got && !vc.form().showing());
    }
    // A single sign-on: a browser window of its own opens at the login page; reaching the final page with the token cookie answers, and
    // the window closes. The error cookie refuses; closing the window or disconnecting cancels.
    {
      SignInLoader loader;
      d.set_page_loader(&loader);
      auto sign_in = [&](const char* login, nv::WebSignInResult* result, String* value) {
        return std::thread([&vc, login, result, value] {
          *result = vc.web_sign_in("Work", "Sign in", login, "https://vpn.test/+CSCOE+/saml_ac_login.html", "acSamlv2Token", "acSamlv2Error", value);
        });
      };
      String value(a);
      nv::WebSignInResult result = nv::WebSignInResult::NoBrowser;
      std::thread t = sign_in("https://idp.test/login?ok", &result, &value);
      for (int i = 0; i < 500 && !vc.question_waiting(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
      for (int i = 0; i < 200 && vc.question_waiting(); ++i) {
        vc.tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
      t.join();
      CHECK(result == nv::WebSignInResult::Done && value.view().equals("T0KEN42"));
      CHECK(vc.sign_in_browser() && !vc.sign_in_browser()->manager() && loader.asked >= 1);
      // (the user's own browser kept none of it)
      String header(a);
      browser::WebUrl url(a);
      CHECK(browser::WebUrl::parse(a, "https://vpn.test/", nullptr, &url));
      d.web_browser().jar().header_for(url, 0, browser::CookieJar::Site::SameSite, false, &header);
      CHECK(header.empty());

      t = sign_in("https://idp.test/login?refused", &result, &value);
      for (int i = 0; i < 500 && !vc.question_waiting(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
      for (int i = 0; i < 200 && vc.question_waiting(); ++i) {
        vc.tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
      t.join();
      CHECK(result == nv::WebSignInResult::Refused && value.view().equals("locked"));

      t = sign_in("https://idp.test/start", &result, &value);
      for (int i = 0; i < 500 && !vc.question_waiting(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
      vc.tick();
      CHECK(vc.sign_in_browser()->manager() && vc.sign_in_browser()->address().equals("https://idp.test/start"));
      vc.sign_in_browser()->close();
      vc.tick();
      t.join();
      CHECK(result == nv::WebSignInResult::Cancelled);

      t = sign_in("https://idp.test/start", &result, &value);
      for (int i = 0; i < 500 && !vc.question_waiting(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
      vc.tick();
      CHECK(vc.sign_in_browser()->manager());
      CHECK(vc.disconnect());
      t.join();
      CHECK(result == nv::WebSignInResult::Cancelled && !vc.sign_in_browser()->manager());

      // GlobalProtect's final response: the result in its headers (the page says nothing), or only in the page; both given back
      auto response_sign_in = [&](const char* login, nv::WebSignInResult* r, String* page, String* headers) {
        return std::thread([&vc, login, r, page, headers] {
          *r = vc.web_sign_in_response("Work", "Single sign-on", login, "https://gp.test/", "<saml-auth-status>", "saml-auth-status", page, headers);
        });
      };
      String page(a), headers(a);
      for (const char* login : {"https://idp.test/login?gp", "https://idp.test/login?gp-page"}) {
        const bool in_headers = StringView(login).ends_with("?gp");
        t = response_sign_in(login, &result, &page, &headers);
        for (int i = 0; i < 500 && !vc.question_waiting(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        for (int i = 0; i < 200 && vc.question_waiting(); ++i) {
          vc.tick();
          std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        t.join();
        CHECK(result == nv::WebSignInResult::Done && !vc.sign_in_browser()->manager());
        CHECK(headers.view().contains("Content-Type: text/html"));
        if (in_headers) CHECK(headers.view().contains("prelogin-cookie: PLC-9") && page.view().contains("Login Successful!"));
        else CHECK(page.view().contains("<prelogin-cookie>PLC-8</prelogin-cookie>") && !headers.view().contains("prelogin-cookie"));
      }
      d.set_page_loader(nullptr);
    }
    // A question the desktop lets go of (no VPN any more) is answered with Cancel, and the padlock goes.
    {
      bool got = true;
      std::thread vpn_thread([&] { got = vc.unlock_vault(false); });
      for (int i = 0; i < 500 && !vc.question_waiting(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
      vc.tick();
      d.set_vpn(nullptr);
      vpn_thread.join();
      CHECK(!got && !padlock.visible() && vpn.prompter == nullptr);
    }
    vc.close();
  }
  CHECK(a.live == 0);
}
