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
#include "Desktop/VpnConnections.hpp"
#include "Browser/CookieJar.hpp"
#include "Browser/Fetcher.hpp"
#include "Browser/WebUrl.hpp"
#include "Desktop/FileStatus.hpp"
#include "Desktop/Format.hpp"
#include "Desktop/WebBrowser.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Utility/ByteText.hpp"

namespace desktop {

using namespace gui;
namespace vpn = network::vpn;
using vpn::VpnState;

namespace {

constexpr int32_t kPad = 12, kGap = 8, kLine = 22, kCommandWidth = 104, kCommandHeight = gui::Painter::kControlHeight, kListWidth = 380, kLabelWidth = 96;
constexpr uint64_t kWaitSliceUs = 200000;   // how often a waiting question looks whether the window is going away

Rect2D rect(int32_t x, int32_t y, int32_t width, int32_t height) {
  return {x, y, static_cast<uint32_t>(width > 0 ? width : 0), static_cast<uint32_t>(height > 0 ? height : 0)};
}

// "Connected", "Reconnecting in 4 s" ...: the state in the user's words.
void state_text(const vpn::VpnStatus& status, String* out) {
  out->clear();
  String number(out->allocator());
  switch (status.state) {
    case VpnState::Disconnected: static_cast<void>(out->assign("Not connected")); break;
    case VpnState::Connecting: static_cast<void>(out->assign("Connecting...")); break;
    case VpnState::Connected: static_cast<void>(out->assign("Connected")); break;
    case VpnState::Disconnecting: static_cast<void>(out->assign("Disconnecting...")); break;
    case VpnState::Reconnecting:
      static_cast<void>(number.append_uint((status.retry_in_ms + 999) / 1000));
      static_cast<void>(format_message(out, status.retry_in_ms ? "Connection lost; trying again in %1 s" : "Connection lost; trying again now", number.view()));
      break;
    case VpnState::Failed:
      static_cast<void>(format_message(out, "Not connected: %1", status.error_text[0] ? StringView(status.error_text) : StringView(vpn::tunnel_error_name(status.error))));
      break;
    case VpnState::Inside: static_cast<void>(out->assign("Inside the corporate network: no tunnel needed")); break;
  }
}

// 1536 -> "1.5 KB": a size the way people read it.
void size_text(uint64_t bytes, String* out) {
  static constexpr const char* kUnits[] = {"bytes", "KB", "MB", "GB", "TB"};
  uint32_t unit = 0;
  uint64_t whole = bytes, tenths = 0;
  while (whole >= 1024 && unit + 1 < sizeof(kUnits) / sizeof(kUnits[0])) {
    tenths = (whole % 1024) * 10 / 1024;
    whole /= 1024;
    ++unit;
  }
  static_cast<void>(out->append_uint(whole));
  if (unit && whole < 100) {
    static_cast<void>(out->append("."));
    static_cast<void>(out->append_uint(tenths));
  }
  static_cast<void>(out->append(" "));
  static_cast<void>(out->append(kUnits[unit]));
}

void address_text(const network::IpAddress& address, String* out) {
  char text[64];
  vpn::IpPrefix prefix;
  prefix.address = address;
  const StringView written(text, vpn::format_prefix(prefix, ArrayView<char>(text, sizeof(text))));
  const uint64_t slash = written.find('/');   // (the address alone, without its length)
  static_cast<void>(out->append(slash == StringView::npos ? written : written.substr(0, slash)));
}

// The host part of a server key ("openvpn:vpn.example.com:1194" -> "vpn.example.com").
StringView key_host(StringView key) {
  const uint64_t first = key.find(':');
  if (first == StringView::npos) return key;
  StringView rest = key.substr(first + 1);
  if (rest.starts_with('[')) {
    const uint64_t close = rest.find(']');
    return close == StringView::npos ? rest : rest.substr(1, close - 1);
  }
  const uint64_t last = rest.find(':');
  return last == StringView::npos ? rest : rest.substr(0, last);
}

// The whole file at `path` (at most `limit` bytes, Corrupt for an empty or larger one) into *out.
filesystem::Status read_whole_file(filesystem::IFileSystem& fs, StringView path, uint64_t limit, ByteBuffer* out) {
  out->clear();
  UniquePointer<filesystem::IFile> file;
  filesystem::Status status = fs.open_file(path, filesystem::OpenMode::Read, &file);
  if (status != filesystem::Status::Ok) return status;
  if (file->size() == 0 || file->size() > limit) return filesystem::Status::Corrupt;
  uint64_t got = 0;
  if (!out->put_zeros(file->size())) [[unlikely]] return filesystem::Status::OutOfMemory;
  status = file->read(0, out->writable_view(), &got);
  if (status == filesystem::Status::Ok && got != out->size()) status = filesystem::Status::Corrupt;
  return status;
}

// The files an imported configuration names (OpenVPN's ca, key, pkcs12, ...), read for the importer from the same file system.
class ImportFiles final : public vpn::IVpnImportFiles {
 public:
  ImportFiles(filesystem::IFileSystem& fs, allocators::IAllocator& allocator) : fs_(fs), allocator_(allocator) {}
  Status read(StringView path, ByteBuffer* out) const override {
    out->clear();
    UniquePointer<filesystem::IFile> file;
    const filesystem::Status opened = fs_.open_file(path, filesystem::OpenMode::Read, &file);
    if (opened == filesystem::Status::NotFound) return Status::NotFound;
    if (opened != filesystem::Status::Ok) return Status::Unreadable;
    if (file->size() > kMaxFileBytes) return Status::TooLarge;
    uint64_t got = 0;
    if (!out->put_zeros(file->size())) [[unlikely]] return Status::Unreadable;
    if (file->read(0, out->writable_view(), &got) != filesystem::Status::Ok || got != out->size()) return Status::Unreadable;
    return Status::Ok;
  }
  Status list(StringView path, List<String>* out) const override {
    out->clear();
    UniquePointer<filesystem::IDirectory> folder;
    const filesystem::Status opened = fs_.open_directory(path, &folder);
    if (opened == filesystem::Status::NotFound || opened == filesystem::Status::NotADirectory) return Status::NotFound;
    if (opened != filesystem::Status::Ok) return Status::Unreadable;
    filesystem::DirectoryEntry entry;
    for (;;) {
      const filesystem::Status next = folder->next(&entry);
      if (next == filesystem::Status::EndOfDirectory) return Status::Ok;
      if (next != filesystem::Status::Ok) [[unlikely]] return Status::Unreadable;
      const StringView name = entry.name.view();
      if (name.empty() || name == "." || name == "..") continue;
      if (out->count() >= kMaxFolderEntries) [[unlikely]] return Status::TooLarge;
      String copy(allocator_);
      if (!copy.assign(name) || !out->push_back(util::move(copy))) [[unlikely]] return Status::Unreadable;
    }
  }

 private:
  filesystem::IFileSystem& fs_;
  allocators::IAllocator& allocator_;
};

}  // namespace

VpnConnections::VpnConnections(allocators::IAllocator& allocator)
    : Frame(allocator), list_label_(allocator), status_label_(allocator), status_value_(allocator), connection_label_(allocator), connection_value_(allocator),
      server_label_(allocator), server_value_(allocator), address_label_(allocator), address_value_(allocator), dns_label_(allocator), dns_value_(allocator),
      traffic_label_(allocator), traffic_value_(allocator), time_label_(allocator), time_value_(allocator), log_label_(allocator), list_(allocator), log_(allocator),
      new_(allocator), import_(allocator), edit_(allocator), delete_(allocator), connect_(allocator), disconnect_(allocator), master_(allocator), close_(allocator), import_again_(allocator),
      list_menu_(allocator), icon_(allocator), tray_menu_(allocator), profile_dialog_(allocator), form_(allocator), identity_(allocator), ask_(allocator),
      file_dialog_(allocator), ids_(allocator), q_connection_(allocator), q_name_(allocator), q_title_(allocator), q_prompt_(allocator), q_key_(allocator),
      q_description_(allocator), answer_(allocator), q_login_(allocator), q_final_(allocator), q_token_cookie_(allocator), q_error_cookie_(allocator),
      q_header_marker_(allocator), answer_headers_(allocator) {
  set_title("VPN Connections");
  set_maximize_enabled(false);
  set_resizable(false);
  set_padding(Insets::all(kPad));
  list_label_.set_text("Connections:");
  list_.set_view_mode(ViewMode::Details);
  list_.add_column("Name", 150);
  list_.add_column("Type", 86);
  list_.add_column("Status", 86);
  list_.on_selection_changed(Handler::immediate(&call<&VpnConnections::picked>, this));
  list_.on_item_activated(Handler::immediate(&call<&VpnConnections::connect_now>, this));   // (Enter and a double click connect)
  status_label_.set_text("Status:");
  connection_label_.set_text("Connection:");
  server_label_.set_text("Server:");
  address_label_.set_text("Address:");
  dns_label_.set_text("DNS servers:");
  traffic_label_.set_text("Traffic:");
  time_label_.set_text("Connected for:");
  log_label_.set_text("Log:");
  log_.set_read_only(true);
  new_.set_text("New...");
  import_.set_text("Import...");
  import_again_.set_text("Import Again...");
  edit_.set_text("Properties");
  delete_.set_text("Delete");
  connect_.set_text("Connect");
  disconnect_.set_text("Disconnect");
  master_.set_text("Master Password...");
  close_.set_text("Close");
  close_.set_default(true);
  new_.on_click(Handler::immediate(&call<&VpnConnections::new_now>, this));
  import_.on_click(Handler::immediate(&call<&VpnConnections::import_now>, this));
  import_again_.on_click(Handler::immediate(&call<&VpnConnections::import_again_now>, this));
  edit_.on_click(Handler::immediate(&call<&VpnConnections::edit_now>, this));
  delete_.on_click(Handler::immediate(&call<&VpnConnections::delete_now>, this));
  connect_.on_click(Handler::immediate(&call<&VpnConnections::connect_now>, this));
  disconnect_.on_click(Handler::immediate(&call<&VpnConnections::disconnect_now>, this));
  master_.on_click(Handler::immediate(&call<&VpnConnections::master_button_now>, this));
  close_.on_click(Handler::immediate(&call<&VpnConnections::close_now>, this));
  // The list's menu: the chosen connection's commands, Properties last; New and Import for the list itself.
  list_connect_ = list_menu_.add_item("Connect", Handler::immediate(&call<&VpnConnections::connect_now>, this));
  list_disconnect_ = list_menu_.add_item("Disconnect", Handler::immediate(&call<&VpnConnections::disconnect_now>, this));
  list_menu_.add_separator();
  list_menu_.add_item("New Connection...", Handler::immediate(&call<&VpnConnections::new_now>, this));
  list_menu_.add_item("Import...", Handler::immediate(&call<&VpnConnections::import_now>, this));
  list_import_again_ = list_menu_.add_item("Import Again...", Handler::immediate(&call<&VpnConnections::import_again_now>, this));
  list_menu_.add_separator();
  list_delete_ = list_menu_.add_item("Delete", Handler::immediate(&call<&VpnConnections::delete_now>, this));
  list_menu_.add_separator();
  list_properties_ = list_menu_.add_item("Properties", Handler::immediate(&call<&VpnConnections::edit_now>, this));
  list_menu_.on_opening(Handler::immediate(&call<&VpnConnections::list_opening>, this));
  list_.set_context_menu(&list_menu_);
  // The padlock: a click opens this window; its menu is made each time it opens (tray_opening).
  icon_.on_click(Handler::immediate(&call<&VpnConnections::open_now>, this));
  icon_.set_context_menu(&tray_menu_);
  tray_menu_.on_opening(Handler::immediate(&call<&VpnConnections::tray_opening>, this));
  for (MenuSlot& slot : slots_) slot.window = this;
  profile_dialog_.on_vault_needed(Handler::immediate(&call<&VpnConnections::vault_for_dialog>, this));
  ask_.on_result(Handler::immediate(&call<&VpnConnections::delete_answered>, this));
  // (in the order Tab visits them)
  Control* const parts[] = {&list_label_, &list_, &new_, &import_, &edit_, &delete_, &status_label_, &status_value_, &connection_label_, &connection_value_,
                            &server_label_, &server_value_, &address_label_, &address_value_, &dns_label_, &dns_value_, &traffic_label_, &traffic_value_,
                            &time_label_, &time_value_, &connect_, &disconnect_, &log_label_, &log_, &master_, &import_again_, &close_};
  for (Control* part : parts) static_cast<void>(add(part));
  update_controls();
  refresh_status(vpn::VpnStatus());
}

VpnConnections::~VpnConnections() {
  // A question still waiting is answered with Cancel, so the VPN's thread does not wait for a window that is gone.
  {
    kernel::ScopedMutex lock(prompt_lock_);
    closing_ = true;
    answered_ = true;
    answer_accepted_ = false;
  }
  prompt_cv_.notify_all();
  if (vpn_) vpn_->set_prompter(nullptr);
  end_sign_in();
}

void VpnConnections::set_vpn(vpn::IVpnControl* control) {
  UiGuard lock(this);
  if (vpn_ == control) return;
  if (vpn_) {
    vpn_->set_prompter(nullptr);
    // A question the old VPN's thread is waiting on is answered with Cancel, so that it can stop.
    {
      kernel::ScopedMutex guard(prompt_lock_);
      if (question_ != Question::None && !answered_) {
        answered_ = true;
        answer_accepted_ = false;
      }
    }
    prompt_cv_.notify_all();
    if (form_.showing() && form_purpose_ == FormPurpose::Question) form_.close();
    if (identity_.showing()) identity_.close();
  }
  vpn_ = control;
  if (vpn_) vpn_->set_prompter(this);
  icon_.set_visible(vpn_ != nullptr);
  shown_profiles_ = shown_status_ = ~0ull;
  refresh_list();
  refresh_status(vpn_ ? vpn_->status() : vpn::VpnStatus());
  update_controls();
}

void VpnConnections::set_file_system(filesystem::IFileSystem* fs) {
  UiGuard lock(this);
  fs_ = fs;
  file_dialog_.set_file_system(fs);
  profile_dialog_.set_file_system(fs);
  update_controls();
}

void VpnConnections::set_notices(NoticeDialog* notices) {
  notices_ = notices;
  file_dialog_.set_notices(notices);
  profile_dialog_.set_notices(notices);
}

bool VpnConnections::open() {
  UiGuard lock(this);
  if (manager()) {
    activate();
    return true;
  }
  if (!prompt_manager_) return false;
  const Rect2D area = prompt_manager_->dialog_area();
  const int32_t free_w = static_cast<int32_t>(area.width) - kWidth, free_h = static_cast<int32_t>(area.height) - kHeight;
  if (bounds().width == 0) set_bounds({area.x + (free_w > 0 ? free_w / 2 : 0), area.y + (free_h > 0 ? free_h / 3 : 0), static_cast<uint32_t>(kWidth), static_cast<uint32_t>(kHeight)});
  shown_profiles_ = shown_status_ = ~0ull;
  shown_log_ = 0;
  if (!prompt_manager_->add_window(this)) return false;
  refresh_list();
  if (vpn_) refresh_status(vpn_->status());
  refresh_log();
  if (Window* win = window()) {
    win->layout();
    win->set_focus(&list_);
  }
  return true;
}

bool VpnConnections::close_requested() {
  // (the window only shows the VPN: closing it changes nothing, and the padlock stays)
  return true;
}

void VpnConnections::tick() {
  UiGuard lock(this);
  if (vpn_) {
    const uint64_t profiles = vpn_->profiles_version();
    if (profiles != shown_profiles_) refresh_list();
    const uint64_t version = vpn_->status_version();
    const vpn::VpnStatus status = vpn_->status();
    const uint64_t second = status.now_ms / 1000;
    const bool ticking = status.state == VpnState::Connected || status.state == VpnState::Inside;
    if (version != shown_status_ || (ticking && second != shown_second_) || status.state == VpnState::Reconnecting) {
      shown_status_ = version;
      shown_second_ = second;
      refresh_status(status);
      announce(status);
      if (manager()) refresh_log();
    }
  }
  bool waiting;
  {
    kernel::ScopedMutex guard(prompt_lock_);
    waiting = question_ != Question::None && !question_shown_ && !answered_;
  }
  if (waiting) show_question();
  if (sign_in_open_) watch_sign_in();
}

// --- The list and the status

void VpnConnections::refresh_list() {
  const uint32_t keep = selected_id();
  ids_.clear();
  list_.clear_items();
  if (vpn_) {
    shown_profiles_ = vpn_->profiles_version();
    vpn_->profile_ids(&ids_);
  }
  const vpn::VpnStatus status = vpn_ ? vpn_->status() : vpn::VpnStatus();
  String name(allocator()), state(allocator());
  int32_t choose = ids_.count() ? 0 : -1;
  for (uint64_t i = 0; i < ids_.count(); ++i) {
    vpn::VpnProtocol protocol = vpn::VpnProtocol::WireGuard;
    if (!vpn_->profile_summary(ids_[i], &name, &protocol)) static_cast<void>(name.assign("?"));
    state.clear();
    if (status.profile_id == ids_[i] && status.state != VpnState::Disconnected) state_text(status, &state);
    const uint64_t cut = state.view().find(':');   // (the list has room for the state, not the reason)
    const StringView cells[3] = {name.view(), vpn::protocol_name(protocol), cut == StringView::npos ? state.view() : state.view().substr(0, cut)};
    list_.add_item(cells, 3, ItemIcon::Drive);
    if (ids_[i] == keep) choose = static_cast<int32_t>(i);
  }
  if (choose >= 0) list_.select_item(choose);
  update_controls();
}

void VpnConnections::refresh_status(const vpn::VpnStatus& status) {
  String text(allocator());
  state_text(status, &text);
  if (status.kill_switch_blocking) static_cast<void>(text.append(". Traffic is blocked until it is back."));
  status_value_.set_text(text.view());
  const bool active = status.profile_id != 0 && status.state != VpnState::Disconnected;
  connection_value_.set_text(active ? StringView(status.profile_name) : StringView());
  text.clear();
  if (active && status.description[0]) {
    static_cast<void>(format_message(&text, "%1 (%2)", vpn::protocol_name(status.protocol), StringView(status.description)));
  } else if (active) {
    static_cast<void>(text.assign(vpn::protocol_name(status.protocol)));
  }
  server_value_.set_text(text.view());
  const bool up = status.state == VpnState::Connected;
  text.clear();
  if (up) {
    // Every address the server gave this end: the IPv4 ones, then the IPv6 ones (the primary one of each first).
    const vpn::TunnelAddresses& a = status.addresses;
    for (uint32_t i = 0, n = a.address_count(); i < n; ++i) {
      if (i) static_cast<void>(text.append(", "));
      address_text(a.address_at(i).address, &text);
    }
    static_cast<void>(text.append(status.full_tunnel ? "  (all traffic)" : "  (some networks)"));
  }
  address_value_.set_text(text.view());
  text.clear();
  if (up)
    for (uint32_t i = 0; i < status.addresses.dns_count && i < vpn::TunnelAddresses::kMaxDns; ++i) {
      if (i) static_cast<void>(text.append(", "));
      address_text(status.addresses.dns[i], &text);
    }
  dns_value_.set_text(text.view());
  text.clear();
  if (up) {
    String sent(allocator()), received(allocator());
    size_text(status.statistics.bytes_sent, &sent);
    size_text(status.statistics.bytes_received, &received);
    static_cast<void>(format_message(&text, "%1 sent, %2 received", sent.view(), received.view()));
  }
  traffic_value_.set_text(text.view());
  text.clear();
  const bool inside = status.state == VpnState::Inside;
  if ((up || inside) && status.now_ms >= status.connected_ms) {
    const uint64_t seconds = (status.now_ms - status.connected_ms) / 1000;
    const uint64_t parts[3] = {seconds / 3600, seconds / 60 % 60, seconds % 60};
    for (uint32_t i = 0; i < 3; ++i) {
      if (i) static_cast<void>(text.append(":"));
      if (i && parts[i] < 10) static_cast<void>(text.append("0"));
      static_cast<void>(text.append_uint(parts[i]));
    }
  }
  time_value_.set_text(text.view());
  // The padlock: closed only while connected; dots while on the way; a bar while the kill switch holds everything back; a house while inside
  // the corporate network without a tunnel.
  const VpnTrayIcon::Look look = up ? VpnTrayIcon::Look::Locked
                                 : inside ? VpnTrayIcon::Look::Inside
                                 : status.kill_switch_blocking ? VpnTrayIcon::Look::Blocked
                                 : status.state == VpnState::Connecting || status.state == VpnState::Reconnecting ? VpnTrayIcon::Look::Connecting
                                                                                                                    : VpnTrayIcon::Look::Unlocked;
  icon_.set_look(look);
  String hint(allocator());
  switch (look) {
    case VpnTrayIcon::Look::Locked: static_cast<void>(format_message(&hint, "VPN: connected to %1", StringView(status.profile_name))); break;
    case VpnTrayIcon::Look::Connecting: static_cast<void>(format_message(&hint, "VPN: connecting to %1", StringView(status.profile_name))); break;
    case VpnTrayIcon::Look::Blocked: static_cast<void>(format_message(&hint, "VPN: %1 is down. Traffic is blocked until it is back.", StringView(status.profile_name))); break;
    case VpnTrayIcon::Look::Unlocked: static_cast<void>(hint.assign("VPN: not connected")); break;
    case VpnTrayIcon::Look::Inside:
      static_cast<void>(format_message(&hint, "VPN: inside the corporate network (%1). No tunnel is needed.", StringView(status.profile_name)));
      break;
  }
  icon_.set_hint(hint.view());
  // The list's status column follows too.
  for (uint64_t i = 0; i < ids_.count(); ++i) {
    text.clear();
    if (status.profile_id == ids_[i] && status.state != VpnState::Disconnected) state_text(status, &text);
    const uint64_t cut = text.view().find(':');
    list_.set_item_text(static_cast<uint32_t>(i), 2, cut == StringView::npos ? text.view() : text.view().substr(0, cut));
  }
  update_controls();
}

void VpnConnections::refresh_log() {
  if (!vpn_) return;
  List<String> lines(allocator());
  vpn_->log_lines(&lines);
  String text(allocator());
  for (const String& line : lines.view()) {
    if (!text.append(line.view()) || !text.append("\n")) [[unlikely]] break;
  }
  if (log_.text().equals(text.view())) return;
  log_.set_text(text.view());
  log_.set_caret(static_cast<uint32_t>(text.size()));   // (the newest line in view)
}

// Connections coming up, failing and ending are said in a toast (kept in Notifications if missed): the user may be in another window.
void VpnConnections::announce(const vpn::VpnStatus& status) {
  if (status.state == announced_ && status.profile_id == announced_profile_) return;
  const VpnState before = announced_;
  const uint32_t before_profile = announced_profile_;
  announced_ = status.state;
  announced_profile_ = status.profile_id;
  if (!toasts_) return;
  String line(allocator());
  const StringView name(status.profile_name);
  if (status.state == VpnState::Connected && (before != VpnState::Connected || before_profile != status.profile_id)) {
    static_cast<void>(format_message(&line, "Connected to %1.", name));
    toasts_->post("VPN", line.view());
  } else if (status.state == VpnState::Failed) {
    static_cast<void>(format_message(&line, "The connection to %1 failed: %2.", name, StringView(status.error_text[0] ? status.error_text : vpn::tunnel_error_name(status.error))));
    toasts_->post("VPN", line.view(), NoticeKind::Error);
  } else if (status.state == VpnState::Reconnecting && before == VpnState::Connected) {
    static_cast<void>(format_message(&line, status.kill_switch_blocking ? "The connection to %1 was lost. Traffic is blocked until it is back." : "The connection to %1 was lost. Trying again.", name));
    toasts_->post("VPN", line.view(), NoticeKind::Warning);
  } else if (status.state == VpnState::Inside && (before != VpnState::Inside || before_profile != status.profile_id)) {
    static_cast<void>(format_message(&line, "%1: this computer is inside the corporate network. No tunnel is needed.", name));
    toasts_->post("VPN", line.view());
  } else if (status.state == VpnState::Disconnected && (before == VpnState::Connected || before == VpnState::Inside)) {
    toasts_->post("VPN", "Disconnected.");
  }
}

void VpnConnections::update_controls() {
  const vpn::VpnStatus status = vpn_ ? vpn_->status() : vpn::VpnStatus();
  const uint32_t id = selected_id();
  const bool chosen = id != 0;
  const bool active = status.state != VpnState::Disconnected && status.state != VpnState::Failed;
  const bool this_one = chosen && active && status.profile_id == id;
  new_.set_enabled(vpn_ != nullptr);
  import_.set_enabled(vpn_ != nullptr && fs_ != nullptr);
  import_again_.set_enabled(can_import_again(id));
  edit_.set_enabled(chosen);
  delete_.set_enabled(chosen);
  connect_.set_enabled(chosen && !this_one);
  disconnect_.set_enabled(active);
  master_.set_enabled(vpn_ != nullptr);
}

void VpnConnections::picked() {
  UiGuard lock(this);
  update_controls();
}

uint32_t VpnConnections::selected_id() const {
  const int32_t index = list_.selected_item();
  return index >= 0 && static_cast<uint64_t>(index) < ids_.count() ? ids_[static_cast<uint64_t>(index)] : 0;
}

void VpnConnections::select_profile(uint32_t id) {
  UiGuard lock(this);
  for (uint64_t i = 0; i < ids_.count(); ++i)
    if (ids_[i] == id) list_.select_item(static_cast<int32_t>(i));
  update_controls();
}

// --- Menus

void VpnConnections::list_opening() {
  const vpn::VpnStatus status = vpn_ ? vpn_->status() : vpn::VpnStatus();
  const uint32_t id = selected_id();
  const bool active = status.state != VpnState::Disconnected && status.state != VpnState::Failed;
  list_connect_->set_enabled(id != 0 && !(active && status.profile_id == id));
  list_disconnect_->set_enabled(active);
  list_delete_->set_enabled(id != 0);
  list_properties_->set_enabled(id != 0);
  list_import_again_->set_enabled(can_import_again(id));
}

// Import Again: for a connection that came from a file, which is read again.
bool VpnConnections::can_import_again(uint32_t id) const {
  if (!id || !vpn_ || !fs_ || profile_dialog_.showing()) return false;
  vpn::VpnProfile profile(allocator());
  return vpn_->get_profile(id, &profile) && profile.settings.has(vpn::keys::kImportedFrom);
}

// The padlock's menu: every connection (the one in use checked), Disconnect, a new connection, and this window last.
void VpnConnections::tray_opening() {
  Menu& menu = tray_menu_.menu();
  while (menu.item_count()) static_cast<void>(menu.remove_item(menu.item(menu.item_count() - 1)));
  const vpn::VpnStatus status = vpn_ ? vpn_->status() : vpn::VpnStatus();
  const bool active = status.state != VpnState::Disconnected && status.state != VpnState::Failed;
  List<uint32_t> ids(allocator());
  if (vpn_) vpn_->profile_ids(&ids);
  String name(allocator());
  uint32_t shown = 0;
  for (uint32_t id : ids.view()) {
    if (shown >= kMaxMenuConnections) break;
    vpn::VpnProtocol protocol = vpn::VpnProtocol::WireGuard;
    if (!vpn_->profile_summary(id, &name, &protocol)) continue;
    slots_[shown].profile_id = id;
    if (MenuItem* item = menu.add_item(name.view(), Handler::immediate(&VpnConnections::on_menu_connection, &slots_[shown]))) item->set_checked(active && status.profile_id == id);
    ++shown;
  }
  if (ids.count() > kMaxMenuConnections) menu.add_item("More Connections...", Handler::immediate(&call<&VpnConnections::open_now>, this));
  if (shown) menu.add_separator();
  if (MenuItem* item = menu.add_item("Disconnect", Handler::immediate(&call<&VpnConnections::disconnect_now>, this))) item->set_enabled(active);
  menu.add_separator();
  if (MenuItem* item = menu.add_item("New VPN Connection...", Handler::immediate(&call<&VpnConnections::new_now>, this))) item->set_enabled(vpn_ != nullptr);
  menu.add_item("VPN Connections", Handler::immediate(&call<&VpnConnections::open_now>, this));
}

void VpnConnections::on_menu_connection(void* context, Control&) {
  auto* slot = static_cast<MenuSlot*>(context);
  static_cast<void>(slot->window->connect_profile(slot->profile_id));
}

// --- Commands

bool VpnConnections::connect_selected() { return connect_profile(selected_id()); }

bool VpnConnections::connect_profile(uint32_t id) {
  UiGuard lock(this);
  if (!vpn_ || !id) return false;
  const vpn::VpnStatus status = vpn_->status();
  if (status.profile_id == id && (status.state == VpnState::Connected || status.state == VpnState::Connecting || status.state == VpnState::Inside)) return true;   // (already)
  if (!vpn_->connect(id)) {
    say(NoticeKind::Error, "The connection could not be started because the VPN is not running.");
    return false;
  }
  update_controls();
  return true;
}

bool VpnConnections::disconnect() {
  UiGuard lock(this);
  if (!vpn_) return false;
  cancel_question();
  vpn_->disconnect();
  update_controls();
  return true;
}

bool VpnConnections::new_connection() {
  UiGuard lock(this);
  WindowManager* wm = dialogs();
  if (!vpn_ || !wm || profile_dialog_.showing()) return false;
  vpn::VpnProfile profile(allocator());
  if (!vpn_->unique_profile_name("New VPN Connection", &profile.name)) [[unlikely]] return false;
  static_cast<void>(profile.settings.set_bool(vpn::keys::kReconnect, true));
  return profile_dialog_.show(*wm, *vpn_, profile, nullptr, Handler::immediate(&call<&VpnConnections::profile_closed>, this));
}

bool VpnConnections::edit_selected() {
  UiGuard lock(this);
  WindowManager* wm = dialogs();
  const uint32_t id = selected_id();
  if (!vpn_ || !wm || !id || profile_dialog_.showing()) return false;
  vpn::VpnProfile profile(allocator());
  if (!vpn_->get_profile(id, &profile)) return false;
  return profile_dialog_.show(*wm, *vpn_, profile, nullptr, Handler::immediate(&call<&VpnConnections::profile_closed>, this));
}

void VpnConnections::profile_closed() {
  UiGuard lock(this);
  if (!profile_dialog_.accepted()) return;
  refresh_list();
  select_profile(profile_dialog_.saved_id());
}

bool VpnConnections::delete_selected() {
  UiGuard lock(this);
  WindowManager* wm = dialogs();
  const uint32_t id = selected_id();
  if (!vpn_ || !wm || !id || ask_.showing()) return false;
  String name(allocator()), line(allocator());
  vpn::VpnProtocol protocol;
  if (!vpn_->profile_summary(id, &name, &protocol) || !format_message(&line, "Delete the VPN connection \"%1\"?", name.view())) return false;
  ask_.set_texts("VPN Connections", line.view(), "Its saved passwords and keys are deleted with it. This cannot be undone.", "Delete", "Cancel");
  ask_.set_default_choice(MessageDialog::Choice::Decline);   // (never Enter by accident)
  delete_id_ = id;
  return ask_.show(*wm);
}

void VpnConnections::delete_answered() {
  UiGuard lock(this);
  const uint32_t id = delete_id_;
  delete_id_ = 0;
  if (!ask_.accepted() || !vpn_ || !id) return;
  if (!vpn_->remove_profile(id)) say(NoticeKind::Error, "The connection could not be deleted because its file could not be written.");
  refresh_list();
}

bool VpnConnections::import_connection() {
  UiGuard lock(this);
  WindowManager* wm = dialogs();
  if (!vpn_ || !wm || !fs_ || file_dialog_.showing()) return false;
  static constexpr FileDialog::Filter kFilters[] = {{"VPN configurations", "conf;ovpn"}, {"All files", "*"}};
  return file_dialog_.show(*wm, FileDialog::Mode::Open, "Import a VPN Connection", kFilters, 2, filesystem::layout::kDownloads,
                           Handler::immediate(&call<&VpnConnections::import_picked>, this));
}

void VpnConnections::import_picked() {
  UiGuard lock(this);
  if (file_dialog_.accepted()) static_cast<void>(import_file(file_dialog_.selected_path()));
}

bool VpnConnections::import_file(StringView path) { return import_path(path, 0); }

bool VpnConnections::import_selected_again() {
  UiGuard lock(this);
  const uint32_t id = selected_id();
  if (!vpn_ || !fs_ || !id) return false;
  vpn::VpnProfile profile(allocator());
  if (!vpn_->get_profile(id, &profile) || !profile.settings.has(vpn::keys::kImportedFrom)) return false;
  String path(allocator());
  if (!path.assign(profile.settings.get(vpn::keys::kImportedFrom))) [[unlikely]] return false;
  return import_path(path.view(), id);
}

// Imports the file at `path`: into a new connection, or (again_id) once more into that one.
bool VpnConnections::import_path(StringView path, uint32_t again_id) {
  UiGuard lock(this);
  WindowManager* wm = dialogs();
  if (!vpn_ || !wm || !fs_ || profile_dialog_.showing()) return false;
  vpn::VpnProfile before(allocator());
  if (again_id && !vpn_->get_profile(again_id, &before)) return false;
  ByteBuffer bytes(allocator());
  const filesystem::Status status = read_whole_file(*fs_, path, kMaxImportBytes, &bytes);
  String line(allocator());
  if (status != filesystem::Status::Ok) {
    static_cast<void>(describe_failure(&line, "\"%1\" could not be imported because %2.", path, status));
    say(NoticeKind::Error, line.view());
    return false;
  }
  // The file's name without its folder and extension names a connection whose file gives it none.
  StringView stem = path;
  const uint64_t slash = stem.rfind('/');
  if (slash != StringView::npos) stem = stem.substr(slash + 1);
  vpn::VpnProfile profile(allocator());
  List<vpn::VpnImportedSecret> secrets(allocator());
  String why(allocator()), notes(allocator());
  // (the full path: the files the configuration names are found next to it)
  const ImportFiles files(*fs_, allocator());
  const bool good = vpn_->import_profile(path, bytes_as_text(bytes.view()), &files, &profile, &secrets, &why, &notes);
  bytes.writable_view().fill(0);   // (it held keys)
  if (!good) {
    static_cast<void>(format_message(&line, "\"%1\" could not be imported. %2", stem, why.view()));
    say(NoticeKind::Error, line.view());
    return false;
  }
  if (again_id) {
    // the same connection: its name, and the choices that are the user's rather than the file's, when the file does not give them
    static constexpr const char* kUserChoices[] = {vpn::keys::kFullTunnel, vpn::keys::kAllowLan, vpn::keys::kKillSwitch, vpn::keys::kReconnect,
                                                   vpn::keys::kAutoConnect, vpn::keys::kIgnoreServerDns, vpn::keys::kIgnoreServerRoutes,
                                                   vpn::keys::kExcludedRoutes, vpn::keys::kDns, vpn::keys::kDnsDomains, vpn::keys::kRoutes,
                                                   vpn::keys::kDhcpInform};
    bool kept = profile.name.assign(before.name.view());
    for (const char* key : kUserChoices)
      if (kept && !profile.settings.has(key) && before.settings.has(key)) kept = profile.settings.set(key, before.settings.get(key));
    if (!kept) [[unlikely]] {
      say(NoticeKind::Error, "The connection could not be imported again because the computer is out of memory.");
      for (vpn::VpnImportedSecret& secret : secrets.view()) secret.value.wipe();
      return false;
    }
    profile.id = again_id;
  } else {
    if (profile.name.empty()) {
      const uint64_t dot = stem.rfind('.');
      static_cast<void>(profile.name.assign(dot == StringView::npos || dot == 0 ? stem : stem.substr(0, dot)));
    }
    String unique(allocator());
    if (vpn_->unique_profile_name(profile.name.view(), &unique)) static_cast<void>(profile.name.assign(unique.view()));
    profile.id = 0;
  }
  // (where it came from: Import Again reads it once more)
  if (!profile.settings.set(vpn::keys::kImportedFrom, path)) {
    if (!notes.empty() && !notes.push_back('\n')) [[unlikely]] notes.clear();
    static_cast<void>(notes.append("The file's path is too long to keep: Import Again will not be offered."));
  }
  // (the notes are lines; the dialog's message line shows the first, which says how many were left out when there are several)
  StringView note = notes.view();
  const uint64_t newline = note.find('\n');
  if (newline != StringView::npos) note = note.substr(0, newline);
  const bool shown = profile_dialog_.show(*wm, *vpn_, profile, &secrets, Handler::immediate(&call<&VpnConnections::profile_closed>, this), note);
  for (vpn::VpnImportedSecret& secret : secrets.view()) secret.value.wipe();
  return shown;
}

// The properties dialog wants to save secrets and the vault is locked: ask for the master password, then let it save.
void VpnConnections::vault_for_dialog() {
  UiGuard lock(this);
  WindowManager* wm = dialogs();
  if (!vpn_ || !wm || form_.showing()) return;
  const bool create = !vpn_->vault_has_master();
  form_purpose_ = FormPurpose::VaultForDialog;
  if (create) {
    const FormDialog::Row rows[2] = {{"New master password:", StringView(), true, 256}, {"Type it again:", StringView(), true, 256}};
    form_.set_extra(StringView(), Handler());
    static_cast<void>(form_.show(*wm, "Master Password", "Choose a master password", "Saved passwords and keys are encrypted with it.",
                                 "It cannot be recovered if you forget it.", rows, 2, "OK", Handler::immediate(&call<&VpnConnections::master_now>, this),
                                 Handler::immediate(&call<&VpnConnections::form_closed>, this)));
  } else {
    const FormDialog::Row rows[1] = {{"Master password:", StringView(), true, 256}};
    form_.set_extra(StringView(), Handler());
    static_cast<void>(form_.show(*wm, "Master Password", "Type your master password", "It opens the saved passwords and keys of your VPN connections.",
                                 StringView(), rows, 1, "OK", Handler::immediate(&call<&VpnConnections::unlock_now>, this),
                                 Handler::immediate(&call<&VpnConnections::form_closed>, this)));
  }
}

bool VpnConnections::change_master_password() {
  UiGuard lock(this);
  WindowManager* wm = dialogs();
  if (!vpn_ || !wm || form_.showing()) return false;
  form_purpose_ = FormPurpose::MasterPassword;
  const bool has = vpn_->vault_has_master();
  const FormDialog::Row with[3] = {{"Current master password:", StringView(), true, 256}, {"New master password:", StringView(), true, 256},
                                   {"Type it again:", StringView(), true, 256}};
  form_.set_extra(has ? StringView("Forgot It...") : StringView(), Handler::immediate(&call<&VpnConnections::reset_vault_now>, this));
  return form_.show(*wm, "Master Password", has ? "Change the master password" : "Choose a master password",
                    "Saved passwords and keys are encrypted with it.", has ? "If you forgot it, Forgot It... deletes them so you can start again." : "It cannot be recovered if you forget it.",
                    has ? with : with + 1, has ? 3 : 2, "OK", Handler::immediate(&call<&VpnConnections::master_now>, this),
                    Handler::immediate(&call<&VpnConnections::form_closed>, this));
}

// The form's check for a new master password (with the current one first when there is one).
void VpnConnections::master_now() {
  if (!vpn_) return;
  const bool has = form_.row_count() == 3;
  const uint32_t fresh = has ? 1 : 0;
  if (form_.value(fresh).empty()) {
    form_.reject("Type the new master password.", fresh);
    return;
  }
  if (!form_.value(fresh).equals(form_.value(fresh + 1))) {
    form_.reject("The two do not match. Type the new master password twice.", fresh + 1);
    return;
  }
  if (!vpn_->vault_set_master(has ? form_.value(0) : StringView(), form_.value(fresh))) {
    if (has) form_.reject("That is not the current master password.", 0);
    else form_.reject("The master password could not be set.", fresh);
  }
}

// The form's check for the master password: it must open the vault.
void VpnConnections::unlock_now() {
  if (!vpn_) return;
  if (!vpn_->vault_unlock(form_.value(0))) form_.reject("That is not the master password.", 0);
}

void VpnConnections::reset_vault_now() {
  // (a warning: everything saved goes; Cancel is the default)
  WindowManager* wm = dialogs();
  if (!wm || ask_.showing()) return;
  ask_.set_texts("VPN Connections", "Delete every saved password and key?", "Use this only if you forgot the master password. You will be asked for them when you connect.", "Delete",
                 "Cancel");
  ask_.set_default_choice(MessageDialog::Choice::Decline);
  ask_.on_result(Handler::immediate(&call<&VpnConnections::reset_answered>, this));
  static_cast<void>(ask_.show(*wm));
}

void VpnConnections::reset_answered() {
  UiGuard lock(this);
  ask_.on_result(Handler::immediate(&call<&VpnConnections::delete_answered>, this));
  if (!ask_.accepted() || !vpn_) return;
  if (!vpn_->vault_reset()) {
    say(NoticeKind::Error, "The saved passwords could not be deleted because the file could not be written.");
    return;
  }
  form_.clear();
  form_.close();
}

void VpnConnections::form_closed() {
  UiGuard lock(this);
  const FormPurpose purpose = form_purpose_;
  form_purpose_ = FormPurpose::None;
  const bool accepted = form_.accepted();
  if (purpose == FormPurpose::Question) {
    answer_question(accepted);
  } else if (purpose == FormPurpose::VaultForDialog && accepted) {
    profile_dialog_.save_again();
  }
  form_.clear();
}

void VpnConnections::say(NoticeKind kind, StringView message) {
  WindowManager* wm = dialogs();
  if (!NoticeDialog::post(notices_, wm, kind, message, "VPN Connections") && toasts_) toasts_->post("VPN Connections", message, kind);
}

// --- The VPN's questions

bool VpnConnections::question_waiting() const {
  kernel::ScopedMutex lock(prompt_lock_);
  return question_ != Question::None && !answered_;
}

// On the VPN's thread: hands the question (its fields are filled) to the desktop's thread and waits for the answer.
bool VpnConnections::post_question(Question kind) {
  // (the fields were filled under prompt_lock_ by the caller, which holds it)
  question_ = kind;
  question_shown_ = false;
  answered_ = false;
  answer_accepted_ = false;
  answer_remember_ = false;
  while (!answered_ && !closing_) prompt_cv_.wait(prompt_lock_, kWaitSliceUs);
  const bool accepted = answered_ && answer_accepted_ && !closing_;
  question_ = Question::None;
  question_shown_ = false;
  return accepted;
}

bool VpnConnections::unlock_vault(bool create) {
  kernel::ScopedMutex lock(prompt_lock_);
  if (!prompt_manager_ || closing_ || question_ != Question::None) return false;
  q_create_ = create;
  return post_question(Question::Unlock);
}

bool VpnConnections::ask_secret(StringView connection, StringView name, String* value, bool* remember) {
  kernel::ScopedMutex lock(prompt_lock_);
  if (!prompt_manager_ || closing_ || question_ != Question::None) return false;
  if (!q_connection_.assign(connection) || !q_name_.assign(name)) [[unlikely]] return false;
  const bool accepted = post_question(Question::Secret);
  const bool good = accepted && value->assign(answer_.view());
  *remember = good && answer_remember_;
  answer_.wipe();
  return good;
}

bool VpnConnections::ask(StringView connection, StringView title, StringView prompt, bool hidden, String* answer) {
  kernel::ScopedMutex lock(prompt_lock_);
  if (!prompt_manager_ || closing_ || question_ != Question::None) return false;
  if (!q_connection_.assign(connection) || !q_title_.assign(title) || !q_prompt_.assign(prompt)) [[unlikely]] return false;
  q_hidden_ = hidden;
  const bool good = post_question(Question::Ask) && answer->assign(answer_.view());
  answer_.wipe();
  return good;
}

bool VpnConnections::confirm_identity(StringView connection, StringView key, const uint8_t (&fingerprint)[32], StringView description, bool changed) {
  kernel::ScopedMutex lock(prompt_lock_);
  if (!prompt_manager_ || closing_ || question_ != Question::None) return false;
  if (!q_connection_.assign(connection) || !q_key_.assign(key) || !q_description_.assign(description)) [[unlikely]] return false;
  static_cast<void>(ByteView(q_fingerprint_, sizeof(q_fingerprint_)).copy_from(ConstByteView(fingerprint, sizeof(fingerprint))));
  q_changed_ = changed;
  return post_question(Question::Identity);
}

vpn::WebSignInResult VpnConnections::web_sign_in(StringView connection, StringView title, StringView login_url, StringView final_url, StringView token_cookie,
                                                 StringView error_cookie, String* value) {
  return start_web_sign_in(connection, title, login_url, final_url, token_cookie, error_cookie, false, value);
}

vpn::WebSignInResult VpnConnections::web_sign_in_page(StringView connection, StringView title, StringView login_url, StringView final_url, StringView marker,
                                                      String* page) {
  if (marker.empty()) [[unlikely]] return vpn::WebSignInResult::Cancelled;
  return start_web_sign_in(connection, title, login_url, final_url, marker, StringView(), true, page);
}

vpn::WebSignInResult VpnConnections::web_sign_in_response(StringView connection, StringView title, StringView login_url, StringView final_url, StringView marker,
                                                          StringView header_marker, String* page, String* headers) {
  headers->clear();
  if (marker.empty() && header_marker.empty()) [[unlikely]] return vpn::WebSignInResult::Cancelled;
  return start_web_sign_in(connection, title, login_url, final_url, marker, StringView(), true, page, header_marker, headers);
}

// (on the VPN thread: posts the sign-in and waits for watch_sign_in() to answer it)
vpn::WebSignInResult VpnConnections::start_web_sign_in(StringView connection, StringView title, StringView login_url, StringView final_url, StringView token,
                                                       StringView error_cookie, bool page, String* value, StringView header_marker, String* headers) {
  kernel::ScopedMutex lock(prompt_lock_);
  if (!sign_in_setup_ || !prompt_manager_) return vpn::WebSignInResult::NoBrowser;
  if (closing_ || question_ != Question::None) [[unlikely]] return vpn::WebSignInResult::Cancelled;
  if (!q_connection_.assign(connection) || !q_title_.assign(title) || !q_login_.assign(login_url) || !q_final_.assign(final_url) ||
      !q_token_cookie_.assign(token) || !q_error_cookie_.assign(error_cookie) || !q_header_marker_.assign(header_marker)) [[unlikely]]
    return vpn::WebSignInResult::Cancelled;
  q_page_ = page;
  answer_headers_.wipe();
  web_result_ = vpn::WebSignInResult::Cancelled;
  const bool accepted = post_question(Question::WebSignIn);
  vpn::WebSignInResult result = accepted ? web_result_ : web_result_ == vpn::WebSignInResult::NoBrowser ? vpn::WebSignInResult::NoBrowser : vpn::WebSignInResult::Cancelled;
  if (accepted && !value->assign(answer_.view())) [[unlikely]] result = vpn::WebSignInResult::Cancelled;
  if (accepted && headers && !headers->assign(answer_headers_.view())) [[unlikely]] result = vpn::WebSignInResult::Cancelled;
  answer_.wipe();
  answer_headers_.wipe();
  return result;
}

// On the desktop's thread: the sign-in's own browser window, made ready and opened at the login page.
bool VpnConnections::show_sign_in() {
  WindowManager* wm = dialogs();
  if (!wm || !sign_in_setup_) return false;
  if (!sign_in_) {
    sign_in_ = UniquePointer<WebBrowser>::make(allocator(), allocator());
    if (!sign_in_) [[unlikely]] return false;
    sign_in_setup_(sign_in_context_, *sign_in_);
    sign_in_->set_cookie_jar(nullptr);   // (its own cookies, whatever the setup did)
  }
  WebBrowser& web = *sign_in_;
  if (web.manager()) web.close();
  web.clear_site_data();   // (a sign-in starts with no cookies: the last one's token must not answer for this one)
  if (web.bounds().width == 0) {
    const Rect2D area = wm->dialog_area();
    const int32_t width = area.width > 900 ? 860 : static_cast<int32_t>(area.width) - 40, height = area.height > 720 ? 660 : static_cast<int32_t>(area.height) - 60;
    web.set_bounds(rect(area.x + (static_cast<int32_t>(area.width) - width) / 2, area.y + (static_cast<int32_t>(area.height) - height) / 3, width, height));
  }
  if (!wm->add_window(&web)) [[unlikely]] return false;
  sign_in_open_ = true;
  if (!web.navigate(q_login_.view())) [[unlikely]] {
    end_sign_in();
    return false;
  }
  return true;
}

// Has the sign-in reached the server's final page (then its token, or its error, is in a cookie there), or was its window closed?
void VpnConnections::watch_sign_in() {
  if (!sign_in_) return;
  WebBrowser& web = *sign_in_;
  bool ours, page = false;
  {
    kernel::ScopedMutex lock(prompt_lock_);
    ours = question_ == Question::WebSignIn && question_shown_ && !answered_;
    page = q_page_;
  }
  if (!ours) {   // (answered elsewhere: a disconnect, the VPN going away)
    end_sign_in();
    return;
  }
  if (!web.manager()) {   // the user closed the window: the sign-in is cancelled
    sign_in_open_ = false;
    {
      kernel::ScopedMutex lock(prompt_lock_);
      web_result_ = vpn::WebSignInResult::Cancelled;
    }
    answer_question(false);
    return;
  }
  if (web.loading() || !web.address().starts_with(q_final_.view())) return;
  if (page) {   // (web_sign_in_page/_response: the result is in the page itself, or in its response's headers, once that page is there)
    ByteBuffer source(allocator());
    String headers(allocator());
    String header_marker(allocator());
    {
      kernel::ScopedMutex lock(prompt_lock_);
      if (!header_marker.assign(q_header_marker_.view())) [[unlikely]] return;
    }
    if (!web.copy_page_source(&source, vpn::kMaxSignInPage) || !web.copy_response_headers(&headers, vpn::kMaxSignInPage)) return;
    const StringView text(source.view());
    StringView marked;
    const bool in_page = !q_token_cookie_.empty() && text.contains(q_token_cookie_.view());
    const bool in_headers = !header_marker.empty() && browser::header_value(headers.view(), header_marker.view(), &marked);
    if (!in_page && !in_headers) return;   // (not yet: an intermediate page on the same server)
    bool accepted;
    {
      kernel::ScopedMutex lock(prompt_lock_);
      answer_.wipe();
      answer_headers_.wipe();
      web_result_ = vpn::WebSignInResult::Done;
      accepted = answer_.assign(text) && answer_headers_.assign(headers.view());
      if (!accepted) [[unlikely]] web_result_ = vpn::WebSignInResult::Cancelled;
      answer_accepted_ = accepted;
      answered_ = true;
    }
    source.writable_view().fill(0);
    headers.wipe();
    end_sign_in();
    prompt_cv_.notify_all();
    return;
  }
  // The cookies the final page's server set, as a request to it would carry them
  browser::WebUrl url(allocator());
  String header(allocator());
  if (!browser::WebUrl::parse(allocator(), web.address(), nullptr, &url)) [[unlikely]] return;
  const uint64_t now_ms = sign_in_clock_ ? sign_in_clock_(sign_in_context_) : 0;
  web.jar().header_for(url, now_ms, browser::CookieJar::Site::SameSite, false, &header);
  StringView token, error;
  bool have_token = false, have_error = false;
  StringView rest = header.view();
  while (!rest.empty()) {
    StringView pair = rest, after;
    if (rest.split_once(';', &pair, &after)) rest = after;
    else rest = StringView();
    StringView name, value;
    if (!pair.trimmed().split_once('=', &name, &value)) continue;
    name = name.trimmed();
    if (!have_token && name.equals(q_token_cookie_.view())) {
      token = value.trimmed();
      have_token = !token.empty();
    } else if (!have_error && !q_error_cookie_.empty() && name.equals(q_error_cookie_.view())) {
      error = value.trimmed();
      have_error = true;
    }
  }
  if (!have_token && !have_error) return;   // (not yet: the page may set it from a script, or go on)
  bool accepted;
  {
    kernel::ScopedMutex lock(prompt_lock_);
    answer_.wipe();
    web_result_ = have_token ? vpn::WebSignInResult::Done : vpn::WebSignInResult::Refused;
    accepted = answer_.assign(have_token ? token : error);
    if (!accepted) [[unlikely]] web_result_ = vpn::WebSignInResult::Cancelled;
    answer_accepted_ = accepted;
    answered_ = true;
  }
  end_sign_in();
  prompt_cv_.notify_all();
}

void VpnConnections::end_sign_in() {
  sign_in_open_ = false;
  if (!sign_in_) return;
  if (sign_in_->manager()) sign_in_->close();
  sign_in_->clear_site_data();
}

// On the desktop's thread: the dialog for the waiting question.
void VpnConnections::show_question() {
  WindowManager* wm = dialogs();
  Question kind;
  {
    kernel::ScopedMutex lock(prompt_lock_);
    kind = question_;
    if (kind == Question::None || question_shown_ || answered_) return;
    // (one dialog at a time: a question waits while the form or the identity dialog is in use)
    if (!wm || form_.showing() || identity_.showing()) {
      if (!wm) {
        answered_ = true;
        answer_accepted_ = false;
        prompt_cv_.notify_all();
      }
      return;
    }
    question_shown_ = true;
  }
  if (kind == Question::WebSignIn) {
    if (!show_sign_in()) {
      {
        kernel::ScopedMutex lock(prompt_lock_);
        web_result_ = vpn::WebSignInResult::NoBrowser;   // (the VPN asks for the token instead)
      }
      answer_question(false);
    }
    return;
  }
  String heading(allocator()), note(allocator()), label(allocator());
  bool shown = false;
  form_purpose_ = FormPurpose::Question;
  switch (kind) {
    case Question::Unlock: {
      if (q_create_) {
        const FormDialog::Row rows[2] = {{"New master password:", StringView(), true, 256}, {"Type it again:", StringView(), true, 256}};
        form_.set_extra(StringView(), Handler());
        shown = form_.show(*wm, "Master Password", "Choose a master password", "The password you asked to save is encrypted with it.",
                           "It cannot be recovered if you forget it.", rows, 2, "OK", Handler::immediate(&call<&VpnConnections::master_now>, this),
                           Handler::immediate(&call<&VpnConnections::form_closed>, this));
      } else {
        const FormDialog::Row rows[1] = {{"Master password:", StringView(), true, 256}};
        form_.set_extra(StringView(), Handler());
        shown = form_.show(*wm, "Master Password", "Type your master password", "A saved password or key of this connection is needed.",
                           "If you forgot it, choose Master Password... in VPN Connections.", rows, 1, "OK",
                           Handler::immediate(&call<&VpnConnections::unlock_now>, this), Handler::immediate(&call<&VpnConnections::form_closed>, this));
      }
      break;
    }
    case Question::Secret: {
      String title_text(allocator());
      const StringView title = vpn_secret_title_text(q_name_.view(), &title_text) ? title_text.view() : vpn_secret_title(q_name_.view());
      static_cast<void>(format_message(&heading, "Connecting to %1", q_connection_.view()));
      static_cast<void>(format_message(&label, "%1:", title));
      static_cast<void>(format_message(&note, "The connection needs its %1, which is not saved.", title));
      const FormDialog::Row rows[1] = {{label.view(), StringView(), true, 16 * 1024}};
      form_.set_extra("Save and Connect", Handler::immediate(&call<&VpnConnections::form_checked>, this));
      shown = form_.show(*wm, "VPN Connection", heading.view(), note.view(), StringView(), rows, 1, "Connect", Handler(),
                         Handler::immediate(&call<&VpnConnections::form_closed>, this));
      break;
    }
    case Question::Ask: {
      static_cast<void>(format_message(&heading, "%1 asks", q_connection_.view()));
      const FormDialog::Row rows[1] = {{"Answer:", StringView(), q_hidden_, 1024}};
      form_.set_extra(StringView(), Handler());
      shown = form_.show(*wm, q_title_.empty() ? StringView("VPN Connection") : q_title_.view(), heading.view(), q_prompt_.view(), StringView(), rows, 1, "OK",
                         Handler(), Handler::immediate(&call<&VpnConnections::form_closed>, this));
      break;
    }
    case Question::Identity:
      form_purpose_ = FormPurpose::None;
      shown = identity_.show(*wm, key_host(q_key_.view()), q_fingerprint_, false, q_changed_, Handler::immediate(&call<&VpnConnections::identity_closed>, this));
      break;
    case Question::WebSignIn:
    case Question::None: break;
  }
  if (!shown) {
    form_purpose_ = FormPurpose::None;
    answer_question(false);
  }
}

// "Save and Connect": the secret is kept in the vault, then the form is accepted as OK would.
void VpnConnections::form_checked() {
  {
    kernel::ScopedMutex lock(prompt_lock_);
    answer_remember_ = true;
  }
  form_.ok_button().click();
}

void VpnConnections::identity_closed() {
  UiGuard lock(this);
  answer_question(identity_.accepted());
}

// The answer from the dialog (desktop's thread) back to the waiting VPN thread.
void VpnConnections::answer_question(bool accepted) {
  {
    kernel::ScopedMutex lock(prompt_lock_);
    if (question_ == Question::None || answered_) return;
    answer_.wipe();
    if (accepted && (question_ == Question::Secret || question_ == Question::Ask) && !answer_.assign(form_.value(0))) [[unlikely]] accepted = false;
    answer_accepted_ = accepted;
    if (!accepted) answer_remember_ = false;
    answered_ = true;
  }
  prompt_cv_.notify_all();
}

// The question the VPN waits on goes unanswered (Cancel): its dialog closes.
void VpnConnections::cancel_question() {
  bool shown;
  {
    kernel::ScopedMutex lock(prompt_lock_);
    if (question_ == Question::None || answered_) return;
    shown = question_shown_;
    if (!shown) {
      answered_ = true;
      answer_accepted_ = false;
    }
  }
  if (!shown) {
    prompt_cv_.notify_all();
    return;
  }
  if (sign_in_open_) {
    {
      kernel::ScopedMutex lock(prompt_lock_);
      web_result_ = vpn::WebSignInResult::Cancelled;
    }
    end_sign_in();
    answer_question(false);
  } else if (form_.showing() && form_purpose_ == FormPurpose::Question) {
    form_.cancel_button().click();
  } else if (identity_.showing()) {
    identity_.cancel_button().click();
  }
}

// --- Keys and layout

bool VpnConnections::on_key(const KeyArgs& args) {
  namespace key = hardware::key;
  if (args.usage == key::kDelete && list_.focused()) {
    static_cast<void>(delete_selected());
    return true;
  }
  if (args.usage == key::kEnter || args.usage == key::kKeypadEnter) {
    if (log_.focused()) return Frame::on_key(args);
    Button* const buttons[] = {&new_, &import_, &edit_, &delete_, &connect_, &disconnect_, &master_, &import_again_};
    for (Button* button : buttons)
      if (button->focused()) {
        button->click();
        return true;
      }
    if (list_.focused()) return Frame::on_key(args);   // (the list activates its item: Connect)
    close_.click();
    return true;
  }
  if (args.usage == key::kEscape) {
    close();
    return true;
  }
  return Frame::on_key(args);
}

void VpnConnections::layout() {
  const Rect2D c = client_rect();
  const int32_t width = static_cast<int32_t>(c.width), height = static_cast<int32_t>(c.height);
  const int32_t bottom = c.y + height - kCommandHeight;
  // Left: the list and its buttons. Right: how the connection is doing, Connect and Disconnect. Below: the log. Bottom: the vault and Close.
  list_label_.set_bounds(rect(c.x, c.y, kListWidth, kLine - 4));
  const int32_t list_bottom = c.y + 250;
  list_.set_bounds(rect(c.x, c.y + kLine, kListWidth, list_bottom - c.y - kLine - kCommandHeight - kGap));
  const int32_t row_y = list_bottom - kCommandHeight;
  // The buttons under the list are as wide as their labels need, and share out what is left of the list's width.
  Button* const row[] = {&new_, &import_, &edit_, &delete_};
  int32_t needed = 3 * kGap;
  for (const Button* b : row) needed += Button::standard_size_for(b->text()).width;
  const int32_t extra = kListWidth > needed ? (kListWidth - needed) / 4 : 0;
  int32_t bx = c.x;
  for (Button* b : row) {
    const int32_t bw = Button::standard_size_for(b->text()).width + extra;
    b->set_bounds(rect(bx, row_y, bw, kCommandHeight));
    bx += bw + kGap;
  }
  const int32_t rx = c.x + kListWidth + 2 * kGap, rw = c.x + width - rx;
  Label* const labels[] = {&status_label_, &connection_label_, &server_label_, &address_label_, &dns_label_, &traffic_label_, &time_label_};
  Label* const values[] = {&status_value_, &connection_value_, &server_value_, &address_value_, &dns_value_, &traffic_value_, &time_value_};
  for (int32_t i = 0; i < 7; ++i) {
    labels[i]->set_bounds(rect(rx, c.y + kLine + i * kLine, kLabelWidth, kLine - 4));
    values[i]->set_bounds(rect(rx + kLabelWidth, c.y + kLine + i * kLine, rw - kLabelWidth, kLine - 4));
  }
  connect_.set_bounds(rect(rx, row_y, kCommandWidth, kCommandHeight));
  disconnect_.set_bounds(rect(rx + kCommandWidth + kGap, row_y, kCommandWidth, kCommandHeight));
  log_label_.set_bounds(rect(c.x, list_bottom + kGap, 200, kLine - 4));
  log_.set_bounds(rect(c.x, list_bottom + kGap + kLine, width, bottom - kGap - (list_bottom + kGap + kLine)));
  const int32_t master_width = Button::standard_size_for(master_.text()).width;
  master_.set_bounds(rect(c.x, bottom, master_width, kCommandHeight));
  import_again_.set_bounds(rect(c.x + master_width + kGap, bottom, Button::standard_size_for(import_again_.text()).width, kCommandHeight));
  close_.set_bounds(rect(c.x + width - kCommandWidth, bottom, kCommandWidth, kCommandHeight));
  Frame::layout();
}

}  // namespace desktop
