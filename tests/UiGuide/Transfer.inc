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
  explicit TransferTestAccess(allocators::IAllocator& a) : trust_(a), user(a), password(a) {}
  void sign_in(const desktop::Site& site, StringView u, StringView p, bool login) override {
    ++sign_ins;
    protocol = site.protocol;
    has_login = login;
    user.assign(login ? u : StringView());
    password.assign(login ? p : StringView());
  }
  void sign_out(const desktop::Site&) override {
    ++sign_outs;
    has_login = false;
  }
  bool trust_key(const desktop::Site& site, String* key) override {
    return site.protocol != desktop::SiteProtocol::FtpPlain && key->assign("test:") && key->append(site.host.view());
  }
  network::HostTrust* trust() override { return &trust_; }

  network::HostTrust trust_;
  String user, password;
  desktop::SiteProtocol protocol = desktop::SiteProtocol::Sftp;
  bool has_login = false;
  int sign_ins = 0, sign_outs = 0;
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
  filesystem::Status set_metadata(StringView path, const filesystem::MetadataChange& change) override { return inner_.set_metadata(path, change); }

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
    if (ftp && access_.user.view().equals("anonymous")) return filesystem::Status::Ok;
    return access_.user.view().equals("ann") && access_.password.view().equals("secret") ? filesystem::Status::Ok : filesystem::Status::LoginFailed;
  }
  filesystem::IFileSystem& inner_;
  TransferTestAccess& access_;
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
      w.layout();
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
