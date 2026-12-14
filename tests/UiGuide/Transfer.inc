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

// File Transfer (docs/FileTransfer.md): the window, its dialogs and the Site Manager, against docs/UserInterfaceGuidelines.md and against a
// server that is a folder of a RAM file system behind a gate: the gate asks for an identity that was accepted and a login that is right,
// the way the SFTP and FTP file systems do.
#include "Desktop/TransferClient.hpp"

namespace {

// The settings a server would be reached with, as the window gave them.
class TransferTestAccess final : public desktop::ITransferAccess {
 public:
  explicit TransferTestAccess(allocators::IAllocator& a) : trust_(a), user(a), password(a), home(a), proxy_password(a), active_address(a), agent(a), allocator_(a) {}
  // A key file that starts with "ENC" is encrypted, and "open" opens it.
  filesystem::Status sign_in(const desktop::Site& site, const desktop::TransferLogin& login) override {
    has_key = false;
    if (login.key_file.size() != 0) {
      const bool encrypted = login.key_file.size() >= 3 && login.key_file[0] == 'E' && login.key_file[1] == 'N' && login.key_file[2] == 'C';
      if (encrypted && login.passphrase.empty()) return filesystem::Status::LoginRequired;
      if (encrypted && !login.passphrase.equals("open")) return filesystem::Status::LoginFailed;
      has_key = true;
    }
    ++sign_ins;
    protocol = site.protocol;
    logon = site.logon;
    active = site.active_mode;
    proxy = site.proxy;
    has_login = login.has_login;
    connections = login.connections;
    prompter = login.prompter;
    answered = false;
    user.assign(login.has_login ? login.user : StringView());
    password.assign(login.has_login ? login.password : StringView());
    proxy_password.assign(login.proxy_password);
    used_agent = login.use_agent;
    has_certificate = login.certificate.size() != 0;
    active_address.assign(login.active_address);
    active_first = login.active_first_port;
    active_last = login.active_last_port;
    return filesystem::Status::Ok;
  }
  void sign_out(const desktop::Site&) override {
    ++sign_outs;
    has_login = false;
    has_key = false;
    prompter = nullptr;
  }
  bool trust_key(const desktop::Site& site, String* key) override {
    return site.protocol != desktop::SiteProtocol::FtpPlain && key->assign("test:") && key->append(site.host.view());
  }
  network::HostTrust* trust() override { return &trust_; }
  filesystem::Status home_folder(const desktop::Site&, String* out) override {
    ++home_calls;
    if (home.empty()) return filesystem::Status::Unsupported;
    return out->assign(home.view()) ? filesystem::Status::Ok : filesystem::Status::OutOfMemory;
  }

  // The agent of the test: a key is the file's text, and its fingerprint "SHA256:" and that text.
  bool agent_available() override { return has_agent; }
  bool agent_keys(List<desktop::TransferAgentKey>* out) override {
    for (const desktop::TransferAgentKey& key : agent.view()) {
      desktop::TransferAgentKey copy(allocator_);
      if (!copy.name.assign(key.name.view()) || !copy.type.assign(key.type.view()) || !copy.fingerprint.assign(key.fingerprint.view()) || !out->push_back(util::move(copy))) return false;
    }
    return true;
  }
  filesystem::Status agent_add(ConstByteView file, StringView passphrase, ConstByteView certificate, StringView name) override {
    const StringView text(reinterpret_cast<const char*>(file.data()), file.size());   // (test data: bytes read as the text they are)
    if (text.starts_with("ENC") && passphrase.empty()) return filesystem::Status::LoginRequired;
    if (text.starts_with("ENC") && !passphrase.equals("open")) return filesystem::Status::LoginFailed;
    if (!text.starts_with("ENC") && !text.starts_with("KEY")) return filesystem::Status::Corrupt;
    desktop::TransferAgentKey key(allocator_);
    if (!key.name.assign(name) || !key.type.assign(certificate.size() ? "ssh-ed25519-cert" : "ssh-ed25519") || !key.fingerprint.assign("SHA256:") || !key.fingerprint.append(text))
      return filesystem::Status::OutOfMemory;
    for (const desktop::TransferAgentKey& held : agent.view())
      if (held.fingerprint.view().equals(key.fingerprint.view())) return filesystem::Status::AlreadyExists;
    return agent.push_back(util::move(key)) ? filesystem::Status::Ok : filesystem::Status::OutOfMemory;
  }
  bool agent_remove(StringView fingerprint) override {
    for (uint64_t i = 0; i < agent.count(); ++i)
      if (agent[i].fingerprint.view().equals(fingerprint)) {
        agent.remove_at(i);
        return true;
      }
    return false;
  }
  void agent_remove_all() override { agent.clear(); }

  network::HostTrust trust_;
  String user, password, home, proxy_password, active_address;
  List<desktop::TransferAgentKey> agent;
  allocators::IAllocator& allocator_;
  bool has_agent = true, used_agent = false, has_certificate = false, agent_refused = false;
  uint16_t active_first = 0, active_last = 0;
  desktop::SiteProtocol protocol = desktop::SiteProtocol::Sftp;
  desktop::SiteLogon logon = desktop::SiteLogon::AskPassword;
  desktop::SiteProxy proxy = desktop::SiteProxy::None;
  desktop::ITransferPrompter* prompter = nullptr;
  bool has_login = false, has_key = false, active = false, answered = false;
  uint32_t connections = 0;
  int sign_ins = 0, sign_outs = 0, home_calls = 0;
};

struct TransferTestRandom final : crypto::IRandom {
  uint64_t next = 1;
  bool fill(ByteView out) override {
    for (uint8_t& b : out) b = static_cast<uint8_t>((next++ * 2654435761u) >> 13);
    return true;
  }
};

struct TransferTestOpener {
  std::string path;
  int calls = 0;
  bool works = true;
  static bool open(void* self, StringView p) {
    auto* o = static_cast<TransferTestOpener*>(self);
    o->path.assign(p.data(), p.size());
    ++o->calls;
    return o->works;
  }
};

// A file system whose /SFTP and /FTPS folders are only let through for a server whose identity is trusted and whose login is "ann" / "secret"
// (or anonymous on FTP).
class TransferGateFs final : public filesystem::IFileSystem {
 public:
  TransferGateFs(filesystem::IFileSystem& inner, TransferTestAccess& access) : inner_(inner), access_(access) {
    for (uint32_t i = 0; i < 32; ++i) identity[i] = static_cast<uint8_t>(i * 7 + 1);
  }
  uint8_t identity[32];
  int gated = 0;

  filesystem::FileSystemInfo info() const override { return inner_.info(); }
  filesystem::Status open_file(StringView path, filesystem::OpenMode mode, UniquePointer<filesystem::IFile>* file) override {
    const filesystem::Status s = gate(path);
    return s == filesystem::Status::Ok ? inner_.open_file(path, mode, file) : s;
  }
  filesystem::Status open_directory(StringView path, UniquePointer<filesystem::IDirectory>* directory) override {
    const filesystem::Status s = gate(path);
    return s == filesystem::Status::Ok ? inner_.open_directory(path, directory) : s;
  }
  filesystem::Status stat(StringView path, filesystem::DirectoryEntry* entry) override {
    const filesystem::Status s = gate(path);
    return s == filesystem::Status::Ok ? inner_.stat(path, entry) : s;
  }
  filesystem::Status create_directory(StringView path) override {
    const filesystem::Status s = gate(path);
    return s == filesystem::Status::Ok ? inner_.create_directory(path) : s;
  }
  filesystem::Status remove(StringView path) override {
    const filesystem::Status s = gate(path);
    return s == filesystem::Status::Ok ? inner_.remove(path) : s;
  }
  filesystem::Status rename(StringView from, StringView to) override {
    const filesystem::Status s = gate(from);
    return s == filesystem::Status::Ok ? inner_.rename(from, to) : s;
  }
  filesystem::Status flush() override { return inner_.flush(); }
  filesystem::Status set_metadata(StringView path, const filesystem::MetadataChange& change) override {
    if (change.set_unix_mode) {   // (the server's chmod)
      mode_path.assign(path.data(), path.size());
      mode = change.unix_mode;
      ++mode_calls;
      return filesystem::Status::Ok;
    }
    return inner_.set_metadata(path, change);
  }
  std::string mode_path;
  uint16_t mode = 0;
  int mode_calls = 0;

 private:
  filesystem::Status gate(StringView path) {
    const bool ssh = path.starts_with("/SFTP/"), ftp = path.starts_with("/FTPS/");
    if (!ssh && !ftp) return filesystem::Status::Ok;
    ++gated;
    StringView rest = path.substr(6), host;
    rest.next_token('/', &host);
    if (access_.protocol != desktop::SiteProtocol::FtpPlain) {
      std::string key = "test:" + std::string(host.data(), host.size());
      const network::HostTrust::Result r = access_.trust_.check(StringView(key.data(), key.size()), identity);
      if (r != network::HostTrust::Result::Match && r != network::HostTrust::Result::New) return filesystem::Status::UntrustedHost;
    }
    if (!access_.has_login) return filesystem::Status::LoginRequired;
    if (access_.logon == desktop::SiteLogon::Agent)
      return access_.used_agent && access_.agent.count() != 0 && !access_.agent_refused && access_.user.view().equals("ann") ? filesystem::Status::Ok : filesystem::Status::LoginFailed;
    if (access_.logon == desktop::SiteLogon::KeyFile) return access_.has_key && access_.user.view().equals("ann") ? filesystem::Status::Ok : filesystem::Status::LoginFailed;
    if (access_.logon == desktop::SiteLogon::Interactive) {
      // The server asks for a code, once for each connection.
      if (access_.answered) return filesystem::Status::Ok;
      if (!access_.prompter) return filesystem::Status::LoginRequired;
      TestAllocator& a = prompt_allocator_;
      List<desktop::TransferPrompt> prompts(a);
      List<String> answers(a);
      desktop::TransferPrompt prompt(a);
      prompt.text.assign("Code: ");
      prompts.push_back(util::move(prompt));
      ++asked;
      if (!access_.prompter->answer("One-time code", "Type the code from your device.", prompts, &answers)) return filesystem::Status::LoginRequired;
      if (answers.count() != 1 || !answers[0].view().equals("123456")) return filesystem::Status::LoginFailed;
      access_.answered = true;
      return filesystem::Status::Ok;
    }
    if (ftp && access_.user.view().equals("anonymous")) return filesystem::Status::Ok;
    return access_.user.view().equals("ann") && access_.password.view().equals("secret") ? filesystem::Status::Ok : filesystem::Status::LoginFailed;
  }
  filesystem::IFileSystem& inner_;
  TransferTestAccess& access_;
  TestAllocator prompt_allocator_;

 public:
  int asked = 0;
};

void transfer_make_file(filesystem::RamFileSystem& fs, const char* path, const char* text) {
  UniquePointer<filesystem::IFile> file;
  uint64_t written = 0;
  if (fs.open_file(path, filesystem::OpenMode::CreateTruncate, &file) == filesystem::Status::Ok)
    file->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(text), strlen(text)), &written);
}
bool transfer_exists(filesystem::RamFileSystem& fs, const char* path) {
  filesystem::DirectoryEntry entry;
  return fs.stat(path, &entry) == filesystem::Status::Ok;
}
uint64_t transfer_size(filesystem::RamFileSystem& fs, const char* path) {
  filesystem::DirectoryEntry entry;
  return fs.stat(path, &entry) == filesystem::Status::Ok ? entry.size : ~0ull;
}
// The row of the item called `name` in a list (-1: none).
int32_t transfer_row(allocators::IAllocator& a, ListView& list, const char* name) {
  String cell(a);
  for (uint32_t i = 0; i < list.item_count(); ++i)
    if (list.item_text(i, 0, &cell) && cell.view().equals(name)) return static_cast<int32_t>(i);
  return -1;
}
bool transfer_log_has(allocators::IAllocator& a, desktop::TransferClient& c, const char* part) {
  String cell(a);
  for (uint32_t i = 0; i < c.log_list().item_count(); ++i)
    if (c.log_list().item_text(i, 0, &cell) && cell.view().contains(part)) return true;
  return false;
}

}  // namespace

static void ui_guide_transfer() {
  using desktop::TransferClient;
  // --- Fingerprints as the tools print them.
  {
    TestAllocator a;
    {
      String text(a);
      uint8_t zero[32] = {}, ones[32];
      for (uint8_t& b : ones) b = 0xFF;
      CHECK(desktop::format_ssh_fingerprint(zero, &text) && text.view().equals("SHA256:AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"));
      CHECK(desktop::format_ssh_fingerprint(ones, &text) && text.view().equals("SHA256://////////////////////////////////////////8"));
      uint8_t count[32];
      for (uint32_t i = 0; i < 32; ++i) count[i] = static_cast<uint8_t>(i * 17);
      CHECK(desktop::format_certificate_fingerprint(count, false, &text) && text.view().equals("00:11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF"));
      CHECK(desktop::format_certificate_fingerprint(count, true, &text) && text.view().equals("10:21:32:43:54:65:76:87:98:A9:BA:CB:DC:ED:FE:0F"));
    }
    CHECK(a.live == 0);
  }

  // --- The window ----------------------------------------------------------------------------------------------------------------------------
  {
    TestAllocator a;
    {
      filesystem::RamFileSystem ram(a);
      const char* const folders[] = {"/Desktop", "/Desktop/photos", "/AppStore", "/AppStore/FileTransfer", "/SFTP", "/SFTP/files.example.org", "/SFTP/files.example.org/home",
                                     "/SFTP/files.example.org/home/docs", "/FTPS", "/FTPS/ftp.example.org", "/FTPS/ftp.example.org/pub"};
      for (const char* folder : folders) CHECK(ram.create_directory(folder) == filesystem::Status::Ok);
      transfer_make_file(ram, "/Desktop/a.txt", "aaaa");
      transfer_make_file(ram, "/Desktop/b.txt", "bb");
      transfer_make_file(ram, "/Desktop/photos/one.png", "png1");
      transfer_make_file(ram, "/SFTP/files.example.org/home/readme.txt", "read me");
      transfer_make_file(ram, "/FTPS/ftp.example.org/pub/notes.txt", "notes");
      TransferTestAccess access(a);
      TransferGateFs fs(ram, access);
      desktop::TransferSites sites(a, &ram);

      Screen screen(a, 1200, 800);
      Theme theme;
      Window w(a, screen.renderer, theme, {1200, 800});
      WindowManager mgr(a);
      mgr.set_dock(DockStyle::Fill);
      w.add(&mgr);
      NoticeDialog notices(a);
      TransferClient c(a);
      c.set_notices(&notices);
      c.set_sites(&sites);
      c.set_access(&access);
      c.set_file_system(&fs);
      CHECK(mgr.add_window(&c));
      layout_checked(w);
      w.render();
      MenuBar& bar = c.menu_bar();
      String cell(a);

      // The menu bar (section 8): the standard order, access keys, About last; every command of a context menu is in it too.
      CHECK(standard_menu_order(bar) && menus_have_access_keys(c, bar) && help_menu_ends_in_about(bar, "File Transfer"));
      CHECK(c.title().equals("File Transfer"));
      for (uint8_t side = 0; side < TransferClient::kPaneCount; ++side) {
        Menu& menu = c.pane_menu(static_cast<TransferClient::PaneId>(side)).menu();
        for (uint32_t i = 0; i < menu.item_count(); ++i) {
          if (menu.item(i)->separator) continue;
          bool found = false;
          for (uint32_t m = 0; m < bar.menu_count(); ++m)
            for (uint32_t k = 0; k < bar.menu(m)->item_count(); ++k) found = found || bar.menu(m)->item(k)->text.view().equals(menu.item(i)->text.view());
          CHECK(found);
        }
      }
      for (uint32_t i = 0; i < c.queue_menu().menu().item_count(); ++i) {
        const MenuItem* item = c.queue_menu().menu().item(i);
        CHECK(item->separator || bar.find_item("Queue", item->text.c_str()));
      }
      // Commands that open a dialog end in an ellipsis; the others do not (8.4).
      CHECK(bar.find_item("File", "Site Manager...") && bar.find_item("File", "Disconnect") && bar.find_item("View", "Refresh") && bar.find_item("Queue", "Stop All Transfers"));

      // Nothing is connected: what needs a server is disabled, not left to complain (5.4). This computer's side shows the desktop folder.
      c.process_events();
      CHECK(c.session() == TransferClient::Session::Disconnected && c.status().equals("Not connected."));
      CHECK(c.folder(TransferClient::kLocal).equals("/Desktop") && c.path_box(TransferClient::kLocal).text().equals("/Desktop"));
      ListView& local = c.list(TransferClient::kLocal);
      ListView& remote = c.list(TransferClient::kRemote);
      CHECK(local.item_count() == 4 && transfer_row(a, local, "..") == 0 && transfer_row(a, local, "photos") == 1 && transfer_row(a, local, "a.txt") == 2);   // folders first
      CHECK(local.item_text(2, 1, &cell) && cell.view().equals("4 B"));
      CHECK(remote.item_count() == 0 && !c.disconnect_button().enabled());
      bar.open_menu(0);
      w.close_popup();
      CHECK(!bar.find_item("File", "Disconnect")->enabled() && !bar.find_item("File", "Reconnect")->enabled() && !bar.find_item("Transfer", "Upload")->enabled() &&
            !bar.find_item("Transfer", "Download")->enabled() && !bar.find_item("Queue", "Process Queue")->enabled() && !bar.find_item("Queue", "Stop All Transfers")->enabled());
      CHECK(bar.find_item("Transfer", "If the File Exists: Ask")->checked() && !bar.find_item("Transfer", "If the File Exists: Skip")->checked());
      CHECK(bar.find_item("View", "Message Log")->checked() && bar.find_item("View", "Transfer Queue")->checked());

      // The labels of the connection row carry access keys: Alt+H is the host box. Enter there connects; with nothing typed it says what is missing.
      alt(w, 'h');
      CHECK(w.focus() == &c.host_box());
      press(w, key::kEnter);
      CHECK(notices.showing() && c.session() == TransferClient::Session::Disconnected && access.sign_ins == 0);
      press(w, key::kEnter);
      CHECK(!notices.showing());
      c.host_box().set_text("not a host!");
      CHECK(!c.connect_quick() && notices.showing());
      press(w, key::kEnter);
      c.host_box().set_text("files.example.org");
      c.port_box().set_text("70000");
      CHECK(!c.connect_quick() && notices.showing() && access.sign_ins == 0);
      press(w, key::kEnter);
      CHECK(!notices.showing());
      c.port_box().set_text("");

      // A whole address in the host box. The server has not been seen before: its identity is shown, and Cancel is the default (Enter and
      // Escape do not trust it).
      c.host_box().set_text("sftp://ann@files.example.org/home");
      w.set_focus(&c.host_box());
      press(w, key::kEnter);
      desktop::ServerIdentityDialog& identity = c.identity_dialog();
      CHECK(identity.showing() && c.session() == TransferClient::Session::Connecting && access.sign_ins == 1 && !access.has_login);
      CHECK(identity.cancel_button().is_default() && w.focus() == &identity.cancel_button() && identity.trust_button().text().equals("Trust and Connect"));
      CHECK(identity.heading_label().text().contains("files.example.org") && identity.heading_label().text().contains("has not been connected to before"));
      CHECK(desktop::format_ssh_fingerprint(fs.identity, &cell) && identity.fingerprint_label().text().equals(cell.view()));
      press(w, key::kEnter);
      CHECK(!identity.showing() && c.session() == TransferClient::Session::Disconnected && remote.item_count() == 0 && sites.known_host_count() == 0);
      CHECK(transfer_log_has(a, c, "was not accepted"));
      {
        // Nobody answered: the server is not left marked as one to ask about (other programs reach it as before).
        uint8_t waiting[network::HostTrust::kFingerprintSize];
        bool changed = false;
        CHECK(!access.trust_.pending("test:files.example.org", waiting, &changed));
        CHECK(access.trust_.check("test:files.example.org", fs.identity) == network::HostTrust::Result::New);
        access.trust_.forget("test:files.example.org");
      }
      // Again, and trusted this time: the identity is kept (also for the next start), and the server asks who it is.
      CHECK(c.reconnect() && identity.showing());
      press(w, key::kEscape);
      CHECK(!identity.showing() && c.session() == TransferClient::Session::Disconnected);
      CHECK(c.reconnect() && identity.showing());
      identity.trust_button().click();
      CHECK(!identity.showing() && sites.known_host_count() == 1 && access.trust_.known("test:files.example.org", nullptr));
      desktop::CredentialsDialog& login = c.credentials_dialog();
      CHECK(login.showing() && login.user_box().text().equals("ann") && c.session() == TransferClient::Session::Connecting);
      login.password_box().set_text("wrong");
      login.ok_button().click();
      CHECK(login.showing() && login.note_label().text().contains("not accepted") && login.password_box().text().empty());
      login.password_box().set_text("secret");
      login.ok_button().click();
      CHECK(!login.showing() && c.session() == TransferClient::Session::Connected && access.has_login && access.password.view().equals("secret"));
      CHECK(c.folder(TransferClient::kRemote).equals("/home") && c.path_box(TransferClient::kRemote).text().equals("/home"));
      CHECK(remote.item_count() == 3 && transfer_row(a, remote, "docs") == 1 && transfer_row(a, remote, "readme.txt") == 2);
      CHECK(c.title().equals("files.example.org - File Transfer") && c.status().equals("Connected to files.example.org.") && c.disconnect_button().enabled());
      CHECK(c.password_box().text().empty());   // (a password does not stay on the screen)
      CHECK(transfer_log_has(a, c, "Connected to files.example.org."));

      // Uploading what is chosen: from the menu, with nothing chosen the command is disabled.
      w.set_focus(&local);
      local.select_item(-1);
      bar.open_menu(3);
      w.close_popup();
      CHECK(!bar.find_item("Transfer", "Upload")->enabled() && !bar.find_item("Transfer", "Add to Queue")->enabled());
      local.select_item(transfer_row(a, local, "a.txt"));
      bar.open_menu(3);
      w.close_popup();
      CHECK(bar.find_item("Transfer", "Upload")->enabled() && !bar.find_item("Transfer", "Download")->enabled() && bar.find_item("Transfer", "Add to Queue")->enabled());
      CHECK(choose(w, bar, "Transfer", "Upload"));
      CHECK(transfer_size(ram, "/SFTP/files.example.org/home/a.txt") == 4 && transfer_row(a, remote, "a.txt") >= 0);   // (the server's side was read again)
      ListView& done = c.queue_list(TransferClient::kSuccessful);
      CHECK(done.item_count() == 1 && done.item_text(0, 0, &cell) && cell.view().equals("/Desktop/a.txt") && done.item_text(0, 1, &cell) && cell.view().equals("Upload"));
      CHECK(done.item_text(0, 2, &cell) && cell.view().equals("/home/a.txt") && done.item_text(0, 4, &cell) && cell.view().equals("Transferred"));
      CHECK(c.queue_list(TransferClient::kQueued).item_count() == 0 && transfer_log_has(a, c, "The queue is finished."));

      // The same file again: it is there already, and the question's first choice changes nothing. Cancel stops that transfer.
      transfer_make_file(ram, "/Desktop/a.txt", "AAAAAAAA");
      c.refresh(TransferClient::kLocal);
      local.select_item(transfer_row(a, local, "a.txt"));
      CHECK(c.upload() == 1);
      desktop::FileExistsDialog& exists = c.exists_dialog();
      CHECK(exists.showing() && exists.action() == desktop::TransferEngine::IfExists::Skip && exists.ok_button().is_default() && !exists.for_all());
      CHECK(exists.heading_label().text().contains("a.txt") && exists.source_label().text().contains("8 B") && exists.target_label().text().contains("4 B"));
      CHECK(exists.choice(2).enabled());   // (the target is shorter: it can be resumed)
      press(w, key::kEscape);
      CHECK(!exists.showing() && transfer_size(ram, "/SFTP/files.example.org/home/a.txt") == 4);
      ListView& failed = c.queue_list(TransferClient::kFailed);
      CHECK(failed.item_count() == 1 && failed.item_text(0, 4, &cell) && cell.view().equals("Stopped"));
      // Retried, and replaced this time.
      c.retry_failed();
      CHECK(exists.showing());
      exists.choose(desktop::TransferEngine::IfExists::Overwrite);
      exists.ok_button().click();
      CHECK(!exists.showing() && transfer_size(ram, "/SFTP/files.example.org/home/a.txt") == 8 && failed.item_count() == 0 && done.item_count() == 2);

      // A folder goes with what is in it. Enter on a file of the server's side downloads it.
      local.select_item(transfer_row(a, local, "photos"));
      CHECK(c.upload() == 1 && transfer_exists(ram, "/SFTP/files.example.org/home/photos/one.png"));
      w.set_focus(&remote);
      remote.select_item(transfer_row(a, remote, "readme.txt"));
      press(w, key::kEnter);
      CHECK(transfer_size(ram, "/Desktop/readme.txt") == 7 && transfer_row(a, local, "readme.txt") >= 0);
      // Enter on a folder opens it; Backspace goes back up and leaves the folder chosen.
      remote.select_item(transfer_row(a, remote, "docs"));
      press(w, key::kEnter);
      CHECK(c.folder(TransferClient::kRemote).equals("/home/docs") && remote.item_count() == 1);
      press(w, key::kBackspace);
      CHECK(c.folder(TransferClient::kRemote).equals("/home") && remote.selected_item() == transfer_row(a, remote, "docs"));
      // A folder typed into the path box; one that is not there leaves the side where it was and says so.
      w.set_focus(&c.path_box(TransferClient::kRemote));
      c.path_box(TransferClient::kRemote).set_text("/home/photos/");
      press(w, key::kEnter);
      CHECK(c.folder(TransferClient::kRemote).equals("/home/photos") && transfer_row(a, remote, "one.png") == 1 && w.focus() == &remote);
      CHECK(!notices.showing());
      CHECK(c.navigate(TransferClient::kRemote, "/nowhere") && notices.showing() && c.folder(TransferClient::kRemote).equals("/home/photos"));
      CHECK(c.path_box(TransferClient::kRemote).text().equals("/home/photos"));
      press(w, key::kEnter);
      CHECK(c.navigate(TransferClient::kRemote, "/home"));

      // A new folder is made and its name can be typed at once.
      w.set_focus(&remote);
      CHECK(c.new_folder() && transfer_exists(ram, "/SFTP/files.example.org/home/New Folder") && remote.renaming());
      type_text(w, "reports");
      press(w, key::kEnter);
      CHECK(!remote.renaming() && transfer_exists(ram, "/SFTP/files.example.org/home/reports") && !transfer_exists(ram, "/SFTP/files.example.org/home/New Folder"));
      CHECK(remote.selected_item() == transfer_row(a, remote, "reports") && remote.selected_item() >= 0);
      // F2 renames; a name with a slash is refused and nothing changes.
      press(w, static_cast<uint8_t>(key::kF1 + 1));
      CHECK(remote.renaming());
      type_text(w, "a/b");
      press(w, key::kEnter);
      CHECK(notices.showing() && transfer_exists(ram, "/SFTP/files.example.org/home/reports"));
      press(w, key::kEnter);
      // Delete asks first, says where, and the button that keeps everything is the default.
      remote.select_item(transfer_row(a, remote, "reports"));
      w.set_focus(&remote);
      press(w, key::kDelete);
      CHECK(c.question().showing() && c.question().default_choice() == MessageDialog::Choice::Decline && c.question().accept_button().text().equals("Delete"));
      press(w, key::kEnter);
      CHECK(!c.question().showing() && transfer_exists(ram, "/SFTP/files.example.org/home/reports") && w.focus() == &remote);   // (the keyboard is back in the list)
      press(w, key::kDelete);
      CHECK(c.question().showing());
      c.question().accept_button().click();
      CHECK(!transfer_exists(ram, "/SFTP/files.example.org/home/reports") && transfer_row(a, remote, "reports") < 0 && transfer_log_has(a, c, "\"reports\" was deleted."));
      // ".." is not a thing to rename, delete or transfer.
      remote.select_item(0);
      CHECK(!c.rename_selected() && !c.ask_delete() && c.download() == 0);

      // The queue without starting it: Add to Queue, then Process Queue; the choice for files that exist comes from the menu.
      CHECK(choose(w, bar, "Transfer", "If the File Exists: Skip"));
      CHECK(c.engine().if_exists() == desktop::TransferEngine::IfExists::Skip);
      w.set_focus(&local);
      local.select_item(transfer_row(a, local, "a.txt"));
      CHECK(c.add_to_queue() == 1 && c.queue_list(TransferClient::kQueued).item_count() == 1 && !c.engine().processing());
      CHECK(c.queue_list(TransferClient::kQueued).item_text(0, 4, &cell) && cell.view().equals("Waiting") && c.status().contains("1 waiting"));
      bar.open_menu(4);
      w.close_popup();
      CHECK(bar.find_item("Queue", "Process Queue")->enabled() && !bar.find_item("Queue", "Process Queue")->checked() && bar.find_item("Queue", "Stop All Transfers")->enabled());
      CHECK(choose(w, bar, "Queue", "Process Queue"));
      CHECK(c.queue_list(TransferClient::kQueued).item_count() == 0 && done.item_count() >= 1);
      CHECK(done.item_text(done.item_count() - 1, 4, &cell) && cell.view().equals("Skipped"));
      c.clear_finished();
      CHECK(done.item_count() == 0);
      c.set_if_exists(desktop::TransferEngine::IfExists::Ask);
      // A waiting transfer taken off the list.
      local.select_item(transfer_row(a, local, "b.txt"));
      CHECK(c.add_to_queue() == 1);
      c.queue_tabs().select_page(TransferClient::kQueued);
      c.queue_list(TransferClient::kQueued).select_item(0);
      CHECK(c.remove_selected() && c.queue_list(TransferClient::kQueued).item_count() == 0 && !transfer_exists(ram, "/SFTP/files.example.org/home/b.txt"));

      // The views can be put away and brought back.
      c.toggle_log();
      CHECK(!c.log_list().visible() && !bar.find_item("View", "Message Log")->checked());
      c.toggle_log();
      c.toggle_queue();
      CHECK(!c.queue_tabs().parent()->visible());
      c.toggle_queue();
      CHECK(c.log_list().visible() && c.queue_tabs().parent()->visible());

      // Closing while transfers are under way asks; the default keeps them.
      c.engine().set_manual(true);
      local.select_item(transfer_row(a, local, "b.txt"));
      CHECK(c.upload() == 1 && c.engine().processing());
      c.close();
      CHECK(c.manager() != nullptr && c.question().showing() && c.question().default_choice() == MessageDialog::Choice::Decline);
      CHECK(c.question().accept_button().text().equals("Stop and Close"));
      press(w, key::kEnter);
      CHECK(c.manager() != nullptr && !c.question().showing() && c.session() == TransferClient::Session::Connected);
      c.engine().set_manual(false);
      c.engine().run_pending();
      c.process_events();
      CHECK(transfer_size(ram, "/SFTP/files.example.org/home/b.txt") == 2);

      // Disconnecting empties the server's side and forgets the password; the identity stays.
      const int outs = access.sign_outs;
      CHECK(choose(w, bar, "File", "Disconnect"));
      CHECK(c.session() == TransferClient::Session::Disconnected && remote.item_count() == 0 && access.sign_outs == outs + 1 && c.title().equals("File Transfer"));
      CHECK(c.reconnect() && !identity.showing() && login.showing());   // (known server; the password is asked again)
      press(w, key::kEscape);
      CHECK(c.session() == TransferClient::Session::Disconnected);
      // A server that shows another identity than the one accepted: said plainly, and not trusted by Enter.
      fs.identity[0] ^= 0x80;
      CHECK(c.reconnect() && identity.showing() && identity.heading_label().text().contains("is not the server it was"));
      press(w, key::kEnter);
      CHECK(!identity.showing() && c.session() == TransferClient::Session::Disconnected);
      fs.identity[0] ^= 0x80;

      // Plain FTP with a name: asked about before anything is sent. Anonymous FTP over TLS needs no question beyond the identity.
      desktop::Site site(a);
      site.protocol = desktop::SiteProtocol::FtpPlain;
      site.host.assign("ftp.example.org");
      site.user.assign("ann");
      const int ins = access.sign_ins;
      CHECK(c.connect(site, "secret") && c.question().showing() && c.question().default_choice() == MessageDialog::Choice::Decline && access.sign_ins == ins);
      press(w, key::kEnter);
      CHECK(!c.question().showing() && c.session() == TransferClient::Session::Disconnected && access.sign_ins == ins);
      CHECK(c.connect(site, "secret") && c.question().showing());
      c.question().accept_button().click();
      CHECK(c.session() == TransferClient::Session::Connected && access.protocol == desktop::SiteProtocol::FtpPlain && c.folder(TransferClient::kRemote).equals("/"));
      CHECK(transfer_row(a, remote, "pub") == 0);
      c.disconnect();
      c.host_box().set_text("ftp.example.org");
      c.user_box().set_text("");
      c.protocol_box().set_selected_index(static_cast<int32_t>(desktop::SiteProtocol::FtpExplicitTls));
      CHECK(c.connect_quick() && identity.showing() && identity.fingerprint_label2().text().size() == 47);   // a certificate: two lines of hex
      identity.trust_button().click();
      CHECK(c.session() == TransferClient::Session::Connected && access.user.view().equals("anonymous") && sites.known_host_count() == 2);
      c.disconnect();

      // --- The Site Manager: a working copy, saved by OK and Connect, left alone by Cancel.
      CHECK(choose(w, bar, "File", "Site Manager..."));
      desktop::SiteManager& manager = c.site_manager();
      CHECK(manager.showing() && manager.site_count() == 0 && !manager.delete_button().enabled() && !manager.connect_button().enabled() && !manager.name_box().enabled());
      CHECK(manager.ok_button().is_default() && manager.new_button().text().equals("New Site"));
      manager.new_button().click();
      CHECK(manager.site_count() == 1 && manager.name_box().enabled() && manager.name_box().text().equals("New Site") && w.focus() == &manager.name_box());
      type_text(w, "Work files");   // (the name was selected: typing replaces it)
      CHECK(manager.name_box().text().equals("Work files") && manager.list().item_text(0, 0, &cell) && cell.view().equals("Work files"));
      // Not right yet: OK says what is wrong and stays.
      manager.ok_button().click();
      CHECK(manager.showing() && !manager.message().empty() && sites.count() == 0);
      manager.host_box().set_text("files.example.org");
      manager.port_box().set_text("abc");
      manager.ok_button().click();
      CHECK(manager.showing() && manager.message().contains("port") && sites.count() == 0);
      manager.port_box().set_text("");
      manager.user_box().set_text("ann");
      manager.remote_box().set_text("/home/docs");
      // Cancel: nothing was saved.
      press(w, key::kEscape);
      CHECK(!manager.showing() && sites.count() == 0 && !manager.accepted());
      c.show_site_manager();
      CHECK(manager.showing() && manager.site_count() == 0);
      CHECK(manager.new_site());
      manager.name_box().set_text("Work files");
      manager.host_box().set_text("files.example.org");
      manager.user_box().set_text("ann");
      manager.remote_box().set_text("/home/docs");
      CHECK(manager.new_site() && manager.site_count() == 2 && manager.name_box().text().equals("New Site"));
      manager.name_box().set_text("work FILES");   // (a name twice)
      manager.host_box().set_text("other.example.org");
      manager.ok_button().click();
      CHECK(manager.showing() && manager.message().contains("same name"));
      manager.name_box().set_text("Public");
      manager.protocol_box().set_selected_index(static_cast<int32_t>(desktop::SiteProtocol::FtpImplicitTls));
      manager.logon_box().set_selected_index(static_cast<int32_t>(desktop::SiteLogon::Anonymous));
      CHECK(!manager.user_box().enabled());
      manager.ok_button().click();
      CHECK(!manager.showing() && manager.accepted() && !manager.connect_requested() && sites.count() == 2 && sites.find("Public") != 0 && sites.find("Work files") != 0);
      CHECK(c.session() == TransferClient::Session::Disconnected);
      // A deleted site is back after Cancel, gone after OK. Connect saves and connects (the password is asked for: none is kept).
      c.show_site_manager();
      CHECK(manager.site_count() == 2);
      manager.select_site(0);
      CHECK(manager.name_box().text().equals("Public") && manager.protocol_box().selected_index() == static_cast<int32_t>(desktop::SiteProtocol::FtpImplicitTls));
      manager.delete_button().click();
      CHECK(manager.site_count() == 1 && manager.message().contains("Cancel"));
      manager.cancel_button().click();
      CHECK(sites.count() == 2);
      c.show_site_manager();
      manager.select_site(0);
      manager.delete_button().click();
      manager.select_site(0);
      CHECK(manager.name_box().text().equals("Work files"));
      manager.connect_button().click();
      CHECK(!manager.showing() && manager.connect_requested() && sites.count() == 1 && sites.find("Public") == 0);
      CHECK(login.showing() && login.user_box().text().equals("ann"));
      login.password_box().set_text("secret");
      login.ok_button().click();
      CHECK(c.session() == TransferClient::Session::Connected && c.folder(TransferClient::kRemote).equals("/home/docs"));

      // --- The commands that came later are in the menus, with an ellipsis where a dialog follows.
      CHECK(bar.find_item("File", "Master Password...") && bar.find_item("Edit", "Settings...") && bar.find_item("File", "File Permissions...") && bar.find_item("File", "View or Edit") &&
            bar.find_item("View", "Synchronized Browsing") && bar.find_item("View", "Compare Folders"));
      CHECK(TransferClient::format_mode(0755, &cell) && cell.view().equals("rwxr-xr-x") && TransferClient::format_mode(0640, &cell) && cell.view().equals("rw-r-----"));
      CHECK(TransferClient::format_mode(04755, &cell) && cell.view().equals("rwsr-xr-x") && TransferClient::format_mode(01777, &cell) && cell.view().equals("rwxrwxrwt"));
      CHECK(TransferClient::format_mode(02644, &cell) && cell.view().equals("rw-r-Sr--"));

      // Settings: how many files at once and how fast. What cannot be used is refused where it was typed; what is taken is kept for the next start.
      desktop::FormDialog& form = c.form();
      CHECK(choose(w, bar, "Edit", "Settings...") && form.showing() && form.row_count() == 6 && form.box(0).text().equals("2") && form.box(1).text().equals("0"));
      CHECK(w.focus() == &form.box(0) && form.ok_button().is_default() && !form.extra_button().visible());
      form.box(0).set_text("0");
      form.ok_button().click();
      CHECK(form.showing() && form.message_label().text().contains("1 to 10") && w.focus() == &form.box(0));
      form.box(0).set_text("3");
      form.box(1).set_text("lots");
      press(w, key::kEnter);
      CHECK(form.showing() && form.message_label().text().contains("download limit") && w.focus() == &form.box(1) && c.engine().max_transfers() != 3);
      form.box(1).set_text("100");
      press(w, key::kEnter);
      CHECK(!form.showing() && c.engine().max_transfers() == 3 && c.engine().speed_limit(desktop::TransferEngine::Direction::Download) == 102400 &&
            c.engine().speed_limit(desktop::TransferEngine::Direction::Upload) == 0);
      CHECK(sites.setting(desktop::TransferSites::kSettingMaxTransfers, 0) == 3 && sites.setting(desktop::TransferSites::kSettingDownloadLimit, 0) == 102400);
      CHECK(choose(w, bar, "Edit", "Settings...") && form.box(0).text().equals("3") && form.box(1).text().equals("100"));
      form.box(1).set_text("0");
      form.box(0).set_text("9");
      press(w, key::kEscape);   // (Cancel changes nothing)
      CHECK(!form.showing() && c.engine().max_transfers() == 3 && c.engine().speed_limit(desktop::TransferEngine::Direction::Download) == 102400);
      CHECK(choose(w, bar, "Edit", "Settings..."));
      form.box(1).set_text("0");
      form.ok_button().click();
      CHECK(!form.showing() && c.engine().speed_limit(desktop::TransferEngine::Direction::Download) == 0);
      // FTP active mode: the address the server is told, and the ports. Empty means found automatically; half a range or a bad address is refused.
      CHECK(choose(w, bar, "Edit", "Settings...") && form.box(3).text().empty() && form.box(4).text().empty() && form.box(5).text().empty());
      form.box(3).set_text("203.0.113");
      form.ok_button().click();
      CHECK(form.showing() && form.message_label().text().contains("203.0.113.7") && w.focus() == &form.box(3));
      form.box(3).set_text("203.0.113.700");
      form.ok_button().click();
      CHECK(form.showing() && w.focus() == &form.box(3));
      form.box(3).set_text(" 203.0.113.7 ");
      form.box(4).set_text("50000");
      form.ok_button().click();
      CHECK(form.showing() && form.message_label().text().contains("both") && w.focus() == &form.box(5));
      form.box(5).set_text("49999");
      form.ok_button().click();
      CHECK(form.showing() && form.message_label().text().contains("last port") && w.focus() == &form.box(5));
      form.box(4).set_text("80");
      form.ok_button().click();
      CHECK(form.showing() && form.message_label().text().contains("1024") && w.focus() == &form.box(4));
      form.box(4).set_text("50000");
      form.box(5).set_text("50010");
      form.ok_button().click();
      {
        String kept(a);
        CHECK(!form.showing() && sites.text(desktop::TransferSites::kSettingActiveAddress, &kept) && kept.view().equals("203.0.113.7") &&
              sites.setting(desktop::TransferSites::kSettingActiveFirstPort, 0) == 50000 && sites.setting(desktop::TransferSites::kSettingActiveLastPort, 0) == 50010);
      }
      CHECK(choose(w, bar, "Edit", "Settings...") && form.box(3).text().equals("203.0.113.7") && form.box(4).text().equals("50000") && form.box(5).text().equals("50010"));
      press(w, key::kEscape);

      // File permissions: the boxes and the number say the same thing; a number that is none is refused; the server is told on OK.
      CHECK(c.navigate(TransferClient::kRemote, "/home"));
      w.set_focus(&remote);
      remote.select_item(-1);
      bar.open_menu(0);
      w.close_popup();
      CHECK(!bar.find_item("File", "File Permissions...")->enabled() && !bar.find_item("File", "View or Edit")->enabled() && !c.ask_permissions());
      remote.select_item(transfer_row(a, remote, "readme.txt"));
      bar.open_menu(0);
      w.close_popup();
      CHECK(bar.find_item("File", "File Permissions...")->enabled() && bar.find_item("File", "View or Edit")->enabled());
      desktop::PermissionsDialog& perms = c.permissions_dialog();
      CHECK(choose(w, bar, "File", "File Permissions...") && perms.showing() && perms.heading_label().text().contains("readme.txt"));
      CHECK(perms.number_box().text().equals("644") && perms.bit_box(0).checked() && perms.bit_box(1).checked() && !perms.bit_box(2).checked() && perms.bit_box(3).checked() &&
            !perms.bit_box(4).checked() && perms.message_label().text().contains("did not say") && !perms.scope_box().enabled() && perms.ok_button().is_default());
      perms.bit_box(2).set_checked(true);
      CHECK(perms.number_box().text().equals("744") && perms.mode() == 0744);
      perms.number_box().set_text("600");
      CHECK(!perms.bit_box(2).checked() && !perms.bit_box(3).checked() && perms.bit_box(1).checked());
      perms.number_box().set_text("9");
      perms.ok_button().click();
      CHECK(perms.showing() && perms.message_label().text().contains("0 to 7") && w.focus() == &perms.number_box() && fs.mode_calls == 0);
      perms.number_box().set_text("640");
      press(w, key::kEnter);
      CHECK(!perms.showing() && fs.mode_calls == 1 && fs.mode == 0640 && fs.mode_path == "/SFTP/files.example.org/home/readme.txt");
      CHECK(transfer_log_has(a, c, "The permissions of \"readme.txt\" were changed.") && w.focus() == &remote);
      // A folder: what is inside can get them too. Cancel leaves the server alone.
      remote.select_item(transfer_row(a, remote, "photos"));
      CHECK(c.ask_permissions() && perms.scope_box().enabled() && perms.scope() == desktop::TransferEngine::ModeScope::OnlyThis);
      perms.scope_box().set_selected_index(1);
      CHECK(perms.scope() == desktop::TransferEngine::ModeScope::Everything);
      press(w, key::kEscape);
      CHECK(!perms.showing() && fs.mode_calls == 1);
      CHECK(c.ask_permissions());
      perms.scope_box().set_selected_index(2);   // the folder and the files inside
      perms.number_box().set_text("600");
      perms.ok_button().click();
      CHECK(fs.mode_calls == 3 && fs.mode == 0600);   // (photos, and one.png in it)

      // Compare Folders: each side says what the other has differently, in words (not by colour alone).
      CHECK(c.navigate(TransferClient::kLocal, "/Desktop"));
      transfer_make_file(ram, "/Desktop/only-here.txt", "x");
      transfer_make_file(ram, "/Desktop/b.txt", "bbbbbb");
      c.refresh(TransferClient::kLocal);
      CHECK(!c.comparing() && choose(w, bar, "View", "Compare Folders") && c.comparing() && bar.find_item("View", "Compare Folders")->checked());
      CHECK(local.item_text(static_cast<uint32_t>(transfer_row(a, local, "only-here.txt")), TransferClient::kCompareColumnLocal, &cell) && cell.view().equals("Only here"));
      CHECK(remote.item_text(static_cast<uint32_t>(transfer_row(a, remote, "docs")), TransferClient::kCompareColumnRemote, &cell) && cell.view().equals("Only here"));
      CHECK(local.item_text(static_cast<uint32_t>(transfer_row(a, local, "photos")), TransferClient::kCompareColumnLocal, &cell) && cell.view().empty());
      CHECK(local.item_text(static_cast<uint32_t>(transfer_row(a, local, "b.txt")), TransferClient::kCompareColumnLocal, &cell) && !cell.view().empty() && !cell.view().equals("Only here"));
      CHECK(remote.item_text(static_cast<uint32_t>(transfer_row(a, remote, "b.txt")), TransferClient::kCompareColumnRemote, &cell) && !cell.view().empty());
      CHECK(local.item_text(0, TransferClient::kCompareColumnLocal, &cell) && cell.view().empty());   // ("..")
      // It follows what happens: once the file is on the server too, neither side has anything to say about it.
      local.select_item(transfer_row(a, local, "only-here.txt"));
      CHECK(c.upload() == 1);
      CHECK(local.item_text(static_cast<uint32_t>(transfer_row(a, local, "only-here.txt")), TransferClient::kCompareColumnLocal, &cell) && cell.view().empty());
      CHECK(remote.item_text(static_cast<uint32_t>(transfer_row(a, remote, "only-here.txt")), TransferClient::kCompareColumnRemote, &cell) && cell.view().empty());
      c.toggle_compare();
      CHECK(!c.comparing() && remote.item_text(static_cast<uint32_t>(transfer_row(a, remote, "docs")), TransferClient::kCompareColumnRemote, &cell) && cell.view().empty());

      // Synchronized Browsing: a step on one side is taken on the other; where the other side cannot follow, it is turned off and said.
      CHECK(choose(w, bar, "View", "Synchronized Browsing") && c.synchronized() && bar.find_item("View", "Synchronized Browsing")->checked());
      w.set_focus(&local);
      local.select_item(transfer_row(a, local, "photos"));
      press(w, key::kEnter);
      CHECK(c.folder(TransferClient::kLocal).equals("/Desktop/photos") && c.folder(TransferClient::kRemote).equals("/home/photos"));
      w.set_focus(&remote);
      press(w, key::kBackspace);
      CHECK(c.folder(TransferClient::kLocal).equals("/Desktop") && c.folder(TransferClient::kRemote).equals("/home") && c.synchronized());
      CHECK(ram.create_directory("/Desktop/solo") == filesystem::Status::Ok);
      c.refresh(TransferClient::kLocal);
      w.set_focus(&local);
      local.select_item(transfer_row(a, local, "solo"));
      press(w, key::kEnter);
      CHECK(c.folder(TransferClient::kLocal).equals("/Desktop/solo") && c.folder(TransferClient::kRemote).equals("/home") && !c.synchronized() && notices.showing());
      press(w, key::kEnter);
      CHECK(!notices.showing() && !bar.find_item("View", "Synchronized Browsing")->checked() && transfer_log_has(a, c, "Synchronized browsing was turned off"));
      CHECK(c.navigate(TransferClient::kLocal, "/Desktop"));

      // Properties is the last command of each side's menu, and Alt+Enter: this computer's files get the property sheet, the server's a notice of
      // what the list knows.
      {
        Menu& menu = c.pane_menu(TransferClient::kRemote).menu();
        CHECK(menu.item(menu.item_count() - 1)->text.view().equals("Properties") && bar.find_item("File", "Properties"));
        w.set_focus(&remote);
        remote.select_item(transfer_row(a, remote, "readme.txt"));
        press(w, key::kEnter, modifier::kLeftAlt);
        CHECK(notices.showing() && c.properties_path().equals("/SFTP/files.example.org/home/readme.txt"));
        press(w, key::kEnter);
        CHECK(!notices.showing());
        static int shown = 0;
        shown = 0;
        c.on_properties({[](void*, Control&) { ++shown; }, nullptr});
        w.set_focus(&local);
        local.select_item(transfer_row(a, local, "a.txt"));
        CHECK(c.show_properties() && shown == 1 && !notices.showing() && c.properties_path().equals("/Desktop/a.txt"));
        local.select_item(0);
        CHECK(!c.show_properties() && shown == 1);   // ("..")
        c.on_properties({});
      }

      // View or Edit: the server's file is fetched and opened; when it is saved, File Transfer offers to put it back.
      TransferTestOpener opener;
      c.set_opener(&TransferTestOpener::open, &opener);
      w.set_focus(&remote);
      remote.select_item(transfer_row(a, remote, "readme.txt"));
      CHECK(c.edit_selected() && c.edit_count() == 1 && opener.calls == 1 && opener.path == "/AppStore/FileTransfer/Edit/1/readme.txt");
      CHECK(transfer_size(ram, "/AppStore/FileTransfer/Edit/1/readme.txt") == 7 && !c.question().showing());
      c.tick(10000000);
      CHECK(!c.question().showing());   // (not changed)
      CHECK(c.edit_selected() && c.edit_count() == 1 && opener.calls == 2);   // (again: the copy that is here is shown)
      transfer_make_file(ram, "/AppStore/FileTransfer/Edit/1/readme.txt", "read me, edited");
      c.tick(20000000);
      CHECK(c.question().showing() && c.question().accept_button().text().equals("Upload") && transfer_size(ram, "/SFTP/files.example.org/home/readme.txt") == 7);
      CHECK(c.question().default_choice() == MessageDialog::Choice::Decline);   // (it replaces the server's file)
      press(w, key::kEnter);
      CHECK(!c.question().showing() && transfer_size(ram, "/SFTP/files.example.org/home/readme.txt") == 7);
      c.tick(30000000);
      CHECK(!c.question().showing());   // (asked once for each save)
      transfer_make_file(ram, "/AppStore/FileTransfer/Edit/1/readme.txt", "read me, edited twice");
      c.tick(40000000);
      CHECK(c.question().showing());
      c.question().accept_button().click();
      CHECK(transfer_size(ram, "/SFTP/files.example.org/home/readme.txt") == 21 && !exists.showing());
      // A folder is not a thing to edit. Disconnecting removes the copies.
      remote.select_item(transfer_row(a, remote, "docs"));
      CHECK(!c.edit_selected());
      c.disconnect();
      CHECK(c.edit_count() == 0 && !transfer_exists(ram, "/AppStore/FileTransfer/Edit/1/readme.txt") && !transfer_exists(ram, "/AppStore/FileTransfer/Edit/1"));
      c.set_opener(nullptr, nullptr);

      // A site without a folder starts where the server puts the user.
      {
        desktop::Site site(a);
        site.host.assign("files.example.org");
        site.user.assign("ann");
        access.home.assign("/home/docs");
        const int calls = access.home_calls;
        CHECK(c.connect(site, "secret") && c.session() == TransferClient::Session::Connected && access.home_calls == calls + 1);
        CHECK(c.folder(TransferClient::kRemote).equals("/home/docs") && access.connections == 4);   // (three files at once, and one connection to look around with)
        access.home.clear();
        c.disconnect();
      }

      // --- Saved passwords live under a master password, which is chosen when the first one is saved.
      TransferTestRandom random;
      sites.set_random(&random);
      sites.set_vault_rounds(8);
      c.show_site_manager();
      manager.select_site(0);
      CHECK(manager.name_box().text().equals("Work files") && !manager.password_box().enabled() && !manager.key_box().enabled() && !manager.browse_button().enabled());
      CHECK(manager.note_label().text().contains("not saved") && !manager.proxy_host_box().enabled() && !manager.active_box().enabled());
      manager.logon_box().set_selected_index(static_cast<int32_t>(desktop::SiteLogon::SavedPassword));
      CHECK(manager.password_box().enabled() && manager.note_label().text().contains("master password"));
      manager.ok_button().click();
      CHECK(manager.showing() && manager.message().contains("password") && !form.showing());   // (none typed, none kept)
      manager.password_box().set_text("secret");
      manager.ok_button().click();
      CHECK(manager.showing() && form.showing() && form.row_count() == 2 && form.heading_label().text().contains("Choose a master password") && !sites.has_master());
      form.box(0).set_text("short");
      form.box(1).set_text("short");
      form.ok_button().click();
      CHECK(form.showing() && form.message_label().text().contains("at least 8"));
      form.box(0).set_text("correct horse");
      form.box(1).set_text("correct house");
      form.ok_button().click();
      CHECK(form.showing() && form.message_label().text().contains("not the same") && w.focus() == &form.box(1) && !sites.has_master());
      form.box(1).set_text("correct horse");
      form.ok_button().click();
      const uint32_t work = sites.find("Work files");
      CHECK(!form.showing() && !manager.showing() && sites.has_master() && sites.unlocked() && sites.has_secret(work, desktop::SecretKind::Password));
      CHECK(form.box(0).text().empty() && manager.password_box().text().empty());   // (nothing typed stays behind)
      // The next start: the vault is closed, and connecting asks for the master password - not for the site's.
      sites.lock();
      {
        desktop::Site site(a);
        CHECK(sites.get(work, &site) && site.logon == desktop::SiteLogon::SavedPassword && c.connect(site, StringView()));
        CHECK(form.showing() && form.row_count() == 1 && form.heading_label().text().contains("locked") && c.session() == TransferClient::Session::Connecting);
        form.box(0).set_text("wrong horse");
        form.ok_button().click();
        CHECK(form.showing() && form.message_label().text().contains("not the master password") && !sites.unlocked());
        form.box(0).set_text("correct horse");
        form.ok_button().click();
        CHECK(!form.showing() && !login.showing() && c.session() == TransferClient::Session::Connected && access.password.view().equals("secret"));
        c.disconnect();
        // Without the master password the site still connects: its own password is asked for, as if none were kept.
        sites.lock();
        CHECK(c.connect(site, StringView()) && form.showing());
        press(w, key::kEscape);
        CHECK(!form.showing() && login.showing() && transfer_log_has(a, c, "master password was not given"));
        press(w, key::kEscape);
        CHECK(c.session() == TransferClient::Session::Disconnected);
      }
      // The site manager says that a password is kept, without showing it; choosing to be asked again forgets it.
      CHECK(sites.unlock("correct horse"));
      c.show_site_manager();
      manager.select_site(0);
      CHECK(manager.password_box().text().empty() && manager.note_label().text().contains("is saved"));
      // A proxy, with its own password; active mode is FTP's and not for a proxy.
      manager.proxy_box().set_selected_index(static_cast<int32_t>(desktop::SiteProxy::Socks5));
      CHECK(manager.proxy_host_box().enabled() && manager.proxy_password_box().enabled());
      manager.ok_button().click();
      CHECK(manager.showing() && manager.message().contains("proxy"));
      manager.proxy_host_box().set_text("proxy.example.org");
      manager.proxy_user_box().set_text("pat");
      manager.proxy_password_box().set_text("through");
      manager.connections_box().set_text("11");
      manager.ok_button().click();
      CHECK(manager.showing() && manager.message().contains("1 to 10"));
      manager.connections_box().set_text("2");
      manager.ok_button().click();
      CHECK(!manager.showing() && sites.has_secret(work, desktop::SecretKind::ProxyPassword));
      {
        desktop::Site site(a);
        CHECK(sites.get(work, &site) && site.proxy == desktop::SiteProxy::Socks5 && site.proxy_host.view().equals("proxy.example.org") && site.connections == 2);
        CHECK(c.connect(site, StringView()) && c.session() == TransferClient::Session::Connected && access.proxy == desktop::SiteProxy::Socks5);
        CHECK(access.proxy_password.view().equals("through") && access.connections == 2 && c.engine().max_transfers() == 1);
        c.disconnect();
        CHECK(c.engine().max_transfers() == 1);
      }
      c.show_site_manager();
      manager.select_site(0);
      manager.proxy_box().set_selected_index(0);
      manager.connections_box().set_text("");
      manager.logon_box().set_selected_index(static_cast<int32_t>(desktop::SiteLogon::AskPassword));
      manager.ok_button().click();
      CHECK(!manager.showing() && !sites.has_secret(work, desktop::SecretKind::Password) && !sites.has_secret(work, desktop::SecretKind::ProxyPassword));
      // Changing the master password; and the way out for somebody who forgot it, which is not the default of its question.
      CHECK(sites.store_secret(work, desktop::SecretKind::Password, "kept"));
      CHECK(choose(w, bar, "File", "Master Password...") && form.showing() && form.row_count() == 3 && form.extra_button().visible());
      form.box(0).set_text("not it");
      form.box(1).set_text("another horse");
      form.box(2).set_text("another horse");
      form.ok_button().click();
      CHECK(form.showing() && form.message_label().text().contains("not the master password"));
      form.box(0).set_text("correct horse");
      form.ok_button().click();
      CHECK(!form.showing() && sites.unlock("another horse") && !sites.unlock("correct horse") && sites.secret(work, desktop::SecretKind::Password, &cell) && cell.view().equals("kept"));
      CHECK(choose(w, bar, "File", "Master Password..."));
      form.extra_button().click();
      CHECK(c.question().showing() && c.question().default_choice() == MessageDialog::Choice::Decline && c.question().accept_button().text().equals("Forget"));
      press(w, key::kEnter);
      CHECK(!c.question().showing() && form.showing() && sites.has_master());
      form.extra_button().click();
      c.question().accept_button().click();
      CHECK(!form.showing() && !sites.has_master() && !sites.has_secret(work, desktop::SecretKind::Password));
      CHECK(choose(w, bar, "File", "Master Password...") && form.row_count() == 2 && !form.extra_button().visible());
      press(w, key::kEscape);

      // --- A key file signs in without a password. One that is encrypted asks for its passphrase, and says when that was wrong.
      transfer_make_file(ram, "/Desktop/id_plain", "KEY plain");
      transfer_make_file(ram, "/Desktop/id_locked", "ENC locked");
      c.show_site_manager();
      manager.select_site(0);
      manager.logon_box().set_selected_index(static_cast<int32_t>(desktop::SiteLogon::KeyFile));
      CHECK(manager.key_box().enabled() && manager.browse_button().enabled() && !manager.password_box().enabled());
      manager.ok_button().click();
      CHECK(manager.showing() && manager.message().contains("private key"));
      manager.browse_button().click();
      CHECK(manager.key_dialog().showing());
      press(w, key::kEscape);
      CHECK(!manager.key_dialog().showing() && manager.showing() && manager.key_box().text().empty());
      manager.key_box().set_text("/Desktop/id_plain");
      manager.protocol_box().set_selected_index(static_cast<int32_t>(desktop::SiteProtocol::FtpExplicitTls));
      manager.ok_button().click();
      CHECK(manager.showing() && manager.message().contains("SFTP only"));
      manager.protocol_box().set_selected_index(static_cast<int32_t>(desktop::SiteProtocol::Sftp));
      manager.connect_button().click();
      CHECK(!manager.showing() && !form.showing() && !login.showing() && c.session() == TransferClient::Session::Connected && access.has_key && access.password.view().empty());
      c.disconnect();
      {
        desktop::Site site(a);
        CHECK(sites.get(work, &site) && site.logon == desktop::SiteLogon::KeyFile && site.key_file.view().equals("/Desktop/id_plain"));
        site.key_file.assign("/Desktop/id_locked");
        CHECK(c.connect(site, StringView()) && form.showing() && form.heading_label().text().contains("id_locked") && c.session() == TransferClient::Session::Connecting);
        form.ok_button().click();
        CHECK(form.showing() && form.message_label().text().contains("passphrase"));   // (nothing typed)
        form.box(0).set_text("shut");
        form.ok_button().click();
        CHECK(form.showing() && form.note_label().text().contains("did not open") && form.box(0).text().empty() && c.session() == TransferClient::Session::Connecting);
        form.box(0).set_text("open");
        press(w, key::kEnter);
        CHECK(!form.showing() && c.session() == TransferClient::Session::Connected && access.has_key);
        c.disconnect();
        CHECK(c.connect(site, StringView()) && form.showing());
        press(w, key::kEscape);
        CHECK(!form.showing() && c.session() == TransferClient::Session::Disconnected && transfer_log_has(a, c, "the key was not opened"));
        // A key file that is not there is said, with its name.
        site.key_file.assign("/Desktop/id_missing");
        CHECK(c.connect(site, StringView()) && notices.showing() && c.session() == TransferClient::Session::Disconnected && transfer_log_has(a, c, "id_missing"));
        press(w, key::kEnter);

        // --- A server that asks its own questions: they are shown as it worded them, and the answers go back to it.
        site.logon = desktop::SiteLogon::Interactive;
        site.key_file.clear();
        const int asked = fs.asked;
        CHECK(c.connect(site, StringView()) && form.showing() && form.row_count() == 1 && form.heading_label().text().equals("One-time code"));
        CHECK(form.label(0).text().equals("Code:") && form.note_label().text().contains("from your device") && !login.showing() && fs.asked == asked + 1);
        form.box(0).set_text("123456");
        form.ok_button().click();
        CHECK(!form.showing() && c.session() == TransferClient::Session::Connected && fs.asked == asked + 2 && form.box(0).text().empty());
        c.disconnect();
        CHECK(c.connect(site, StringView()) && form.showing());
        form.box(0).set_text("000000");
        form.ok_button().click();
        CHECK(!form.showing() && notices.showing() && c.session() == TransferClient::Session::Disconnected && transfer_log_has(a, c, "did not accept the answers"));
        press(w, key::kEnter);
        CHECK(c.connect(site, StringView()) && form.showing());
        press(w, key::kEscape);
        CHECK(!form.showing() && !notices.showing() && c.session() == TransferClient::Session::Disconnected && transfer_log_has(a, c, "questions were not answered"));
      }
      // --- The key agent. Its window lists the keys; a key comes in from a file (with its passphrase when it has one) and goes out again.
      {
        desktop::KeyAgentDialog& agent = c.key_agent_dialog();
        CHECK(choose(w, bar, "File", "Key Agent...") && agent.showing() && agent.key_count() == 0);
        CHECK(w.focus() == &agent.add_button() && !agent.remove_button().enabled() && !agent.remove_all_button().enabled() && agent.close_button().is_default());
        // Add Key... opens the file dialog; Escape there changes nothing.
        agent.add_button().click();
        CHECK(c.agent_file_dialog().showing());
        press(w, key::kEscape);
        CHECK(!c.agent_file_dialog().showing() && agent.showing() && agent.key_count() == 0);
        // A plain key goes straight in, and its certificate with it when one lies beside it.
        transfer_make_file(ram, "/Desktop/id_plain-cert.pub", "CERT");
        CHECK(c.add_agent_key("/Desktop/id_plain") && agent.key_count() == 1 && access.agent.count() == 1 && access.agent[0].type.view().equals("ssh-ed25519-cert"));
        CHECK(agent.message_label().text().contains("was added") && agent.selected_fingerprint().equals("SHA256:KEY plain") && agent.remove_button().enabled());
        {
          String name(a), print(a);
          CHECK(agent.list().item_text(0, 0, &name) && name.view().equals("id_plain") && agent.list().item_text(0, 2, &print) && print.view().equals("SHA256:KEY plain"));
        }
        // The same key again is said to be there already.
        CHECK(c.add_agent_key("/Desktop/id_plain") && agent.key_count() == 1 && agent.message_label().text().contains("already"));
        // What is not a key, and what is not there.
        transfer_make_file(ram, "/Desktop/notes.txt", "just notes");
        CHECK(c.add_agent_key("/Desktop/notes.txt") && agent.key_count() == 1 && agent.message_label().text().contains("does not hold a private key"));
        CHECK(!c.add_agent_key("/Desktop/id_nowhere") && agent.message_label().text().contains("could not be read"));
        // An encrypted key asks for its passphrase: empty and wrong ones are refused, Cancel adds nothing, the right one adds it.
        CHECK(c.add_agent_key("/Desktop/id_locked") && form.showing() && form.row_count() == 1 && agent.key_count() == 1);
        form.ok_button().click();
        CHECK(form.showing() && form.message_label().text().contains("passphrase"));
        form.box(0).set_text("wrong");
        press(w, key::kEnter);
        CHECK(form.showing() && form.note_label().text().contains("did not open") && form.box(0).text().empty() && agent.key_count() == 1);
        press(w, key::kEscape);
        CHECK(!form.showing() && agent.showing() && agent.key_count() == 1);
        CHECK(c.add_agent_key("/Desktop/id_locked") && form.showing());
        form.box(0).set_text("open");
        press(w, key::kEnter);
        CHECK(!form.showing() && agent.key_count() == 2 && access.agent.count() == 2 && agent.selected_fingerprint().equals("SHA256:KEY plain"));
        // Delete removes the chosen key (its file stays); the choice moves to what is left.
        w.set_focus(&agent.list());
        press(w, key::kDelete);
        CHECK(agent.key_count() == 1 && access.agent.count() == 1 && agent.selected_fingerprint().equals("SHA256:ENC locked") && agent.message_label().text().contains("removed"));
        {
          filesystem::DirectoryEntry entry;
          CHECK(ram.stat("/Desktop/id_plain", &entry) == filesystem::Status::Ok);
        }
        // Remove All asks first, and Cancel is what Enter chooses.
        agent.remove_all_button().click();
        CHECK(c.question().showing() && c.question().default_choice() == MessageDialog::Choice::Decline);
        press(w, key::kEnter);
        CHECK(!c.question().showing() && agent.key_count() == 1);
        agent.remove_all_button().click();
        c.question().accept_button().click();
        CHECK(!c.question().showing() && agent.key_count() == 0 && access.agent.count() == 0 && !agent.remove_all_button().enabled() && !agent.remove_button().enabled());
        press(w, key::kEscape);
        CHECK(!agent.showing());

        // A site that signs in with the agent: with no key in it nothing is sent and the notice says where keys are added.
        c.show_site_manager();
        manager.select_site(0);
        manager.logon_box().set_selected_index(static_cast<int32_t>(desktop::SiteLogon::Agent));
        CHECK(!manager.password_box().enabled() && !manager.key_box().enabled() && manager.note_label().text().contains("Key Agent"));
        manager.protocol_box().set_selected_index(static_cast<int32_t>(desktop::SiteProtocol::FtpExplicitTls));
        manager.ok_button().click();
        CHECK(manager.showing() && manager.message().contains("SFTP only"));
        manager.protocol_box().set_selected_index(static_cast<int32_t>(desktop::SiteProtocol::Sftp));
        const int before = access.sign_ins;
        manager.connect_button().click();
        CHECK(!manager.showing() && notices.showing() && access.sign_ins == before && c.session() == TransferClient::Session::Disconnected && transfer_log_has(a, c, "holds no keys"));
        press(w, key::kEnter);
        // With a key it signs in, without a password and without a question.
        CHECK(c.add_agent_key("/Desktop/id_plain") && access.agent.count() == 1);
        desktop::Site site(a);
        CHECK(sites.get(work, &site) && site.logon == desktop::SiteLogon::Agent && c.connect(site, StringView()));
        CHECK(c.session() == TransferClient::Session::Connected && access.used_agent && access.password.view().empty() && !login.showing() && !form.showing());
        // (the settings of active mode went along)
        CHECK(access.active_address.view().equals("203.0.113.7") && access.active_first == 50000 && access.active_last == 50010);
        c.disconnect();
        // A server that takes none of the keys: said so, and no password dialog in its place.
        access.agent_refused = true;
        CHECK(c.connect(site, StringView()) && !login.showing() && notices.showing() && transfer_log_has(a, c, "key of the key agent"));
        press(w, key::kEnter);
        access.agent_refused = false;
        access.agent.clear();
        // Without an agent on the computer the command says so.
        access.has_agent = false;
        c.show_key_agent();
        CHECK(!c.key_agent_dialog().showing() && notices.showing());
        press(w, key::kEnter);
        access.has_agent = true;
      }
      // Back to a password that is asked for, as the checks below expect.
      c.show_site_manager();
      manager.select_site(0);
      manager.logon_box().set_selected_index(static_cast<int32_t>(desktop::SiteLogon::AskPassword));
      manager.connect_button().click();
      CHECK(login.showing());
      login.password_box().set_text("secret");
      login.ok_button().click();
      CHECK(c.session() == TransferClient::Session::Connected && c.folder(TransferClient::kRemote).equals("/home/docs"));

      // What was saved is there for the next start: the sites and the identities.
      {
        desktop::TransferSites again(a, &ram);
        network::HostTrust trust(a);
        again.load_known_hosts(trust);
        CHECK(again.count() == 1 && again.find("Work files") != 0 && again.known_host_count() == 2 && trust.known("test:files.example.org", nullptr));
      }
      // Closing the window (nothing under way) disconnects.
      c.close();
      CHECK(c.manager() == nullptr && c.session() == TransferClient::Session::Disconnected);
    }
    CHECK(a.live == 0);
  }
}
