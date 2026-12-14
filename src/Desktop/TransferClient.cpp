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

#include "Desktop/TransferClient.hpp"
#include "Desktop/DirectoryListing.hpp"
#include "Desktop/FileStatus.hpp"
#include "Desktop/Format.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Kernel/Delay.hpp"
#include "Kernel/Thread.hpp"

namespace desktop {

using namespace gui;
using filesystem::Status;
using IfExists = TransferEngine::IfExists;
using ItemState = TransferEngine::State;

namespace {

constexpr uint8_t kKeyF2 = hardware::key::kF1 + 1, kKeyF5 = hardware::key::kF1 + 4;
// The columns of a queue list.
constexpr uint32_t kQueueStatusColumn = 4;

// "/a/b/" -> "/a/b", "a" -> "/a", "" -> "/": a folder as a side names it.
bool normalize_folder(StringView text, String* out) {
  text = text.trimmed();
  while (text.size() > 1 && text[text.size() - 1] == '/') text = text.first(text.size() - 1);
  out->clear();
  if (text.empty() || text[0] != '/')
    if (!out->push_back('/')) [[unlikely]] return false;
  return out->append(text);
}

bool number_text(uint64_t value, String* out) {
  out->clear();
  return out->append_uint(value);
}

// A name a file or folder can have on either side.
bool valid_name(StringView name) { return !name.empty() && !name.contains('/') && !name.equals(".") && !name.equals("..") && name.size() <= filesystem::kMaxNameLength; }

constexpr uint64_t kMaxKeyFileBytes = 64 * 1024;
constexpr uint32_t kMaxEdits = 32, kMinMasterBytes = 8;
constexpr int32_t kCompareWidth = 110;
constexpr uint64_t kMaxLimitKib = 4 * 1024 * 1024;
constexpr int64_t kMinActivePort = 1024;

// "203.0.113.7": four numbers up to 255 with dots between them.
bool valid_ipv4(StringView text) {
  uint32_t parts = 0;
  StringView rest = text, part;
  while (rest.next_token('.', &part)) {
    uint64_t value = 0;
    if (part.empty() || part.size() > 3 || !part.parse_uint(&value) || value > 255) return false;
    ++parts;
  }
  return parts == 4 && !text.ends_with('.');
}

uint64_t engine_now(void*) { return hardware::uptime_us(); }

void wipe(ByteBuffer& buffer) {
  buffer.writable_view().fill(0);
  buffer.clear();
}

StringView last_component(StringView path) {
  const uint64_t slash = path.rfind('/');
  return slash == StringView::npos ? path : path.substr(slash + 1);
}

}  // namespace

// While one is alive the engine's "something changed" is only noted; the last one to go looks at what was noted.
struct TransferClient::Busy {
  explicit Busy(TransferClient* client) : client_(client) { __atomic_add_fetch(&client->in_command_, 1, __ATOMIC_SEQ_CST); }
  ~Busy() {
    if (__atomic_sub_fetch(&client_->in_command_, 1, __ATOMIC_SEQ_CST) == 0 && __atomic_load_n(&client_->events_, __ATOMIC_SEQ_CST)) client_->process_events();
  }
  Busy(const Busy&) = delete;
  Busy& operator=(const Busy&) = delete;
  TransferClient* client_;
};

template <uint32_t Index>
void TransferClient::on_if_exists(void* self, Control&) { static_cast<TransferClient*>(self)->set_if_exists(static_cast<IfExists>(Index)); }

template <uint8_t Id>
void TransferClient::on_pane_picked(void* self, Control&) {
  auto* client = static_cast<TransferClient*>(self);
  client->last_active_ = static_cast<PaneId>(Id);
  client->update_commands();
}

TransferClient::TransferClient(allocators::IAllocator& allocator)
    : Frame(allocator), engine_(allocator), menu_(allocator), connect_row_(allocator), status_bar_(allocator), sides_(allocator), bottom_(allocator), host_label_(allocator),
      user_label_(allocator), password_label_(allocator), port_label_(allocator), protocol_label_(allocator), status_(allocator), host_(allocator), user_(allocator),
      password_box_(allocator), port_(allocator), protocol_(allocator), connect_(allocator), disconnect_(allocator), log_(allocator), panes_{Pane(allocator), Pane(allocator)},
      tabs_(allocator), queues_{QueueList(allocator), QueueList(allocator), QueueList(allocator)}, queue_menu_(allocator), progress_(allocator), ask_(allocator),
      credentials_(allocator), identity_(allocator), exists_(allocator), site_manager_(allocator), form_(allocator), permissions_(allocator), agent_dialog_(allocator), agent_files_(allocator), site_(allocator), waiting_site_(allocator), password_(allocator),
      waiting_password_(allocator), user_name_(allocator), remote_root_(allocator), trust_key_(allocator),
      properties_path_(allocator), passphrase_(allocator), proxy_password_(allocator), key_bytes_(allocator), cert_bytes_(allocator), agent_key_(allocator), agent_cert_(allocator), agent_path_(allocator), active_address_(allocator), edits_(allocator), home_site_(allocator), prompts_(allocator), prompt_name_(allocator), prompt_instruction_(allocator), prompt_answers_(allocator),
      stash_(allocator), banners_(allocator) {
  set_title("File Transfer");
  set_bounds({50, 30, 1100, 700});
  set_padding(Insets::all(4));
  set_minimize_enabled(true);

  build_menus();

  // The row that connects: a host (or a whole address), who signs in, the port and how the connection is secured.
  connect_row_.set_dock(DockStyle::Top);
  connect_row_.set_size(0, gui::Painter::kControlHeight + 6);
  connect_row_.set_padding(Insets::all(3));
  host_label_.set_text("Host:");
  user_label_.set_text("User name:");
  password_label_.set_text("Password:");
  port_label_.set_text("Port:");
  protocol_label_.set_text("Protocol:");
  password_box_.set_password(true);
  host_.set_max_length(TransferSites::kMaxHostBytes + TransferSites::kMaxUserBytes + TransferSites::kMaxFolderBytes);
  user_.set_max_length(TransferSites::kMaxUserBytes);
  password_box_.set_max_length(255);
  port_.set_max_length(5);
  for (uint32_t i = 0; i < kSiteProtocolCount; ++i) protocol_.add_item(site_protocol_name(static_cast<SiteProtocol>(i)));
  protocol_.set_selected_index(0);
  connect_.set_text("Connect");
  disconnect_.set_text("Disconnect");
  connect_.on_click({&call<&TransferClient::connect_now>, this});
  disconnect_.on_click({&call<&TransferClient::disconnect>, this});
  struct Part {
    Control* control;
    int32_t width;
  };
  // (the whole row fits the window's width, 1100: the buttons are as wide as their labels need)
  const Part row[] = {{&host_label_, 40},     {&host_, 160},    {&user_label_, 80}, {&user_, 110},    {&password_label_, 72}, {&password_box_, 110},
                      {&port_label_, 40},     {&port_, 52},     {&protocol_label_, 66}, {&protocol_, 150},
                      {&connect_, gui::Button::standard_size_for("Connect").width}, {&disconnect_, gui::Button::standard_size_for("Disconnect").width}};
  for (const Part& part : row) {
    part.control->set_dock(DockStyle::Left);
    part.control->set_size(part.width, 0);
    connect_row_.add(part.control);
  }

  status_bar_.set_style(PanelStyle::Sunken);
  status_bar_.set_dock(DockStyle::Bottom);
  status_bar_.set_size(0, 22);
  progress_.set_dock(DockStyle::Right);
  progress_.set_size(180, 0);
  progress_.set_visible(false);
  status_.set_dock(DockStyle::Fill);
  status_bar_.add(&progress_);
  status_bar_.add(&status_);

  // What happened, newest last.
  log_.set_dock(DockStyle::Top);
  log_.set_size(0, 96);
  log_.set_view_mode(ViewMode::Details);
  log_.add_column("Messages", 1040);

  // The queue: what waits or runs, what failed or was stopped, what arrived.
  bottom_.set_dock(DockStyle::Bottom);
  bottom_.set_size(0, 170);
  tabs_.set_dock(DockStyle::Fill);
  static constexpr StringView kTabs[kQueueTabCount] = {"Queued Files", "Failed Transfers", "Successful Transfers"};
  queue_menu_stop_ = queue_menu_.add_item("Stop Transfer", {&call<&TransferClient::stop_selected_now>, this});
  queue_menu_remove_ = queue_menu_.add_item("Remove from List", {&call<&TransferClient::remove_selected_now>, this});
  queue_menu_.add_separator();
  queue_menu_retry_ = queue_menu_.add_item("Retry Failed Transfers", {&call<&TransferClient::retry_failed>, this});
  queue_menu_clear_ = queue_menu_.add_item("Clear Finished Transfers", {&call<&TransferClient::clear_finished>, this});
  queue_menu_.on_opening(Handler::immediate(&call<&TransferClient::update_queue_menu>, this));
  for (uint32_t i = 0; i < kQueueTabCount; ++i) {
    ListView& list = queues_[i].list;
    list.set_view_mode(ViewMode::Details);
    list.add_column("File", 330);
    list.add_column("Direction", 80);
    list.add_column("Goes To", 330);
    list.add_column("Size", 80, Align::Right);
    list.add_column("Status", 240);
    list.set_extended_selection(true);
    list.set_context_menu(&queue_menu_);
    list.on_selection_changed(Handler::immediate(&call<&TransferClient::update_commands>, this));
    tabs_.add_page(kTabs[i], &list);
  }
  tabs_.on_selection_changed(Handler::immediate(&call<&TransferClient::update_commands>, this));
  bottom_.add(&tabs_);

  sides_.set_dock(DockStyle::Fill);
  build_pane(kLocal, "This computer:");
  build_pane(kRemote, "Server:");
  panes_[kLocal].panel.set_dock(DockStyle::Left);
  panes_[kLocal].panel.set_size(540, 0);
  panes_[kRemote].panel.set_dock(DockStyle::Fill);
  sides_.add(&panes_[kLocal].panel);
  sides_.add(&panes_[kRemote].panel);
  panes_[kLocal].list.on_selection_changed(Handler::immediate(&on_pane_picked<kLocal>, this));
  panes_[kRemote].list.on_selection_changed(Handler::immediate(&on_pane_picked<kRemote>, this));
  panes_[kLocal].list.on_item_activated({&on_activated<kLocal>, this});
  panes_[kRemote].list.on_item_activated({&on_activated<kRemote>, this});
  panes_[kLocal].list.on_item_renamed({&on_renamed<kLocal>, this});
  panes_[kRemote].list.on_item_renamed({&on_renamed<kRemote>, this});
  panes_[kLocal].list.set_drag_source(&on_drag<kLocal>, this);
  panes_[kRemote].list.set_drag_source(&on_drag<kRemote>, this);
  panes_[kLocal].menu.on_opening(Handler::immediate(&on_pane_menu<kLocal>, this));
  panes_[kRemote].menu.on_opening(Handler::immediate(&on_pane_menu<kRemote>, this));

  add(&menu_);
  add(&connect_row_);
  add(&status_bar_);
  add(&log_);
  add(&bottom_);
  add(&sides_);   // Fill goes last

  static_cast<void>(panes_[kLocal].folder.assign("/"));
  static_cast<void>(panes_[kRemote].folder.assign("/"));
  engine_.set_changed(&TransferClient::on_engine_changed, this);
  TransferEngine::TimeSource time;
  time.now_us = &engine_now;
  engine_.set_time_source(time);
  site_manager_.on_vault_needed({&call<&TransferClient::sites_need_vault>, this});
  agent_dialog_.on_add({&call<&TransferClient::agent_add_now>, this});
  agent_dialog_.on_remove({&call<&TransferClient::agent_remove_now>, this});
  agent_dialog_.on_remove_all({&call<&TransferClient::agent_remove_all_now>, this});
  apply_settings();
  say("Type a server's name in the Host box and choose Connect, or pick a saved server in the Site Manager.");
  update_commands();
  update_status();
}

TransferClient::~TransferClient() {
  // The worker must be gone before anything it reports to is (and one that waits for an answer is told there is none).
  cancel_prompt();
  engine_.set_processing(false);
  engine_.drop_commands();
  engine_.set_file_system(nullptr);
  engine_.set_changed(nullptr, nullptr);
}

void TransferClient::build_menus() {
  menu_.set_dock(DockStyle::Top);
  menu_.set_size(0, 22);
  menu_.on_opening(Handler::immediate(&call<&TransferClient::update_commands>, this));
  if (Menu* file = menu_.add_menu("File")) {
    file->add_item("Site Manager...", {&call<&TransferClient::show_site_manager>, this});
    file->add_item("Master Password...", {&call<&TransferClient::show_master_password>, this});
    file->add_item("Key Agent...", {&call<&TransferClient::show_key_agent>, this});
    disconnect_item_ = file->add_item("Disconnect", {&call<&TransferClient::disconnect>, this});
    reconnect_item_ = file->add_item("Reconnect", {&call<&TransferClient::reconnect_now>, this});
    file->add_separator();
    new_folder_item_ = file->add_item("New Folder", {&call<&TransferClient::new_folder_now>, this});
    rename_item_ = file->add_item("Rename", {&call<&TransferClient::rename_now>, this}, "F2");
    delete_item_ = file->add_item("Delete", {&call<&TransferClient::delete_ask_now>, this}, "Del");
    edit_item_ = file->add_item("View or Edit", {&call<&TransferClient::edit_now>, this});
    permissions_item_ = file->add_item("File Permissions...", {&call<&TransferClient::permissions_now>, this});
    properties_item_ = file->add_item("Properties", {&call<&TransferClient::properties_now>, this}, "Alt+Enter");
    file->add_separator();
    file->add_item("Close", {&call<&TransferClient::close_now>, this});
  }
  if (Menu* edit = menu_.add_menu("Edit")) {
    select_all_item_ = edit->add_item("Select All", {&call<&TransferClient::select_all_now>, this}, "Ctrl+A");
    edit->add_separator();
    edit->add_item("Settings...", {&call<&TransferClient::show_settings>, this});
  }
  if (Menu* view = menu_.add_menu("View")) {
    view->add_item("Refresh", {&call<&TransferClient::refresh_now>, this}, "F5");
    up_item_ = view->add_item("Up One Level", {&call<&TransferClient::up_now>, this}, "Backspace");
    view->add_separator();
    log_item_ = view->add_item("Message Log", {&call<&TransferClient::toggle_log>, this});
    queue_item_ = view->add_item("Transfer Queue", {&call<&TransferClient::toggle_queue>, this});
    view->add_separator();
    sync_item_ = view->add_item("Synchronized Browsing", {&call<&TransferClient::toggle_sync>, this});
    compare_item_ = view->add_item("Compare Folders", {&call<&TransferClient::toggle_compare>, this});
  }
  if (Menu* transfer = menu_.add_menu("Transfer")) {
    upload_item_ = transfer->add_item("Upload", {&call<&TransferClient::upload_now>, this});
    download_item_ = transfer->add_item("Download", {&call<&TransferClient::download_now>, this});
    add_item_ = transfer->add_item("Add to Queue", {&call<&TransferClient::queue_now>, this});
    transfer->add_separator();
    // What happens to a file whose target is there already (in the order of TransferEngine::IfExists).
    static constexpr StringView kTexts[TransferEngine::kIfExistsCount] = {"If the File Exists: Ask", "If the File Exists: Replace", "If the File Exists: Replace If Newer",
                                                                         "If the File Exists: Resume", "If the File Exists: Keep Both", "If the File Exists: Skip"};
    static constexpr void (*kHandlers[TransferEngine::kIfExistsCount])(void*, Control&) = {&on_if_exists<0>, &on_if_exists<1>, &on_if_exists<2>,
                                                                                         &on_if_exists<3>, &on_if_exists<4>, &on_if_exists<5>};
    for (uint32_t i = 0; i < TransferEngine::kIfExistsCount; ++i) if_exists_items_[i] = transfer->add_item(kTexts[i], {kHandlers[i], this});
    transfer->add_separator();
    times_item_ = transfer->add_item("Keep Modification Times", {&call<&TransferClient::toggle_preserve_times>, this});
  }
  if (Menu* queue = menu_.add_menu("Queue")) {
    process_item_ = queue->add_item("Process Queue", {&call<&TransferClient::toggle_processing>, this});
    queue->add_separator();
    stop_item_ = queue->add_item("Stop Transfer", {&call<&TransferClient::stop_selected_now>, this});
    stop_all_item_ = queue->add_item("Stop All Transfers", {&call<&TransferClient::stop_all>, this});
    retry_item_ = queue->add_item("Retry Failed Transfers", {&call<&TransferClient::retry_failed>, this});
    queue->add_separator();
    remove_item_ = queue->add_item("Remove from List", {&call<&TransferClient::remove_selected_now>, this});
    clear_item_ = queue->add_item("Clear Finished Transfers", {&call<&TransferClient::clear_finished>, this});
  }
  if (Menu* help = menu_.add_menu("Help")) help->add_item("About File Transfer", {&call<&TransferClient::about>, this});
  static constexpr char kTitleKeys[] = {'f', 'e', 'v', 't', 'q', 'h'};
  for (uint32_t m = 0; m < menu_.menu_count() && m < sizeof(kTitleKeys); ++m) menu_.menu(m)->set_title_access_key(kTitleKeys[m]);
}

void TransferClient::build_pane(PaneId id, StringView title) {
  Pane& pane = panes_[id];
  pane.panel.set_padding(Insets::all(2));
  pane.header.set_dock(DockStyle::Top);
  pane.header.set_size(0, 26);
  pane.header.set_padding(Insets::all(1));
  pane.title.set_text(title);
  pane.title.set_dock(DockStyle::Left);
  pane.title.set_size(104, 0);
  pane.path.set_dock(DockStyle::Fill);
  pane.path.set_max_length(TransferSites::kMaxFolderBytes);
  pane.header.add(&pane.title);
  pane.header.add(&pane.path);
  pane.list.set_dock(DockStyle::Fill);
  pane.list.set_view_mode(ViewMode::Details);
  pane.list.add_column("Name", 230);
  pane.list.add_column("Size", 80, Align::Right);
  pane.list.add_column("Type", 90);
  pane.list.add_column("Modified", 120);
  if (id == kRemote) pane.list.add_column("Permissions", 90);
  // What the other side has differently (View > Compare Folders): narrow until that is turned on.
  pane.list.add_column("Compared", 0);
  pane.list.set_extended_selection(true);
  // What can be done to what is chosen, where it is; every command is in the menu bar too.
  pane.menu_transfer = pane.menu.add_item(id == kLocal ? "Upload" : "Download", {id == kLocal ? &call<&TransferClient::upload_now> : &call<&TransferClient::download_now>, this});
  pane.menu_queue = pane.menu.add_item("Add to Queue", {&call<&TransferClient::queue_now>, this});
  pane.menu.add_separator();
  pane.menu_new_folder = pane.menu.add_item("New Folder", {&call<&TransferClient::new_folder_now>, this});
  pane.menu_rename = pane.menu.add_item("Rename", {&call<&TransferClient::rename_now>, this});
  pane.menu_delete = pane.menu.add_item("Delete", {&call<&TransferClient::delete_ask_now>, this});
  if (id == kRemote) {
    pane.menu_edit = pane.menu.add_item("View or Edit", {&call<&TransferClient::edit_now>, this});
    pane.menu_permissions = pane.menu.add_item("File Permissions...", {&call<&TransferClient::permissions_now>, this});
  }
  pane.menu.add_separator();
  pane.menu_refresh = pane.menu.add_item("Refresh", {&call<&TransferClient::refresh_now>, this});
  pane.menu.add_separator();
  pane.menu_properties = pane.menu.add_item("Properties", {&call<&TransferClient::properties_now>, this});
  pane.list.set_context_menu(&pane.menu);
  pane.panel.add(&pane.header);
  pane.panel.add(&pane.list);
}

void TransferClient::set_file_system(filesystem::IFileSystem* fs) {
  Busy busy(this);
  UiGuard lock(this);
  if (fs == fs_) return;
  if (session_ != Session::Disconnected) drop_session(false);
  engine_.drop_commands();
  engine_.set_file_system(fs);
  fs_ = fs;
  site_manager_.set_file_system(fs);
  agent_files_.set_file_system(fs);
  clear_pane(kLocal);
  if (fs_) static_cast<void>(navigate(kLocal, filesystem::layout::kDesktop));
  update_commands();
}

void TransferClient::set_clock(const uint64_t* now_us) {
  for (Pane& pane : panes_) pane.list.set_clock(now_us);
  for (QueueList& queue : queues_) queue.list.set_clock(now_us);
  log_.set_clock(now_us);
  site_manager_.set_clock(now_us);
  agent_dialog_.set_clock(now_us);
  agent_files_.set_clock(now_us);
}

void TransferClient::set_sites(TransferSites* sites) {
  UiGuard lock(this);
  sites_ = sites;
  if (sites_) {
    const int64_t transfers = sites_->setting(TransferSites::kSettingMaxTransfers, 2);
    const int64_t down = sites_->setting(TransferSites::kSettingDownloadLimit, 0), up = sites_->setting(TransferSites::kSettingUploadLimit, 0);
    transfers_ = transfers < 1 ? 1 : transfers > TransferEngine::kMaxTransfers ? TransferEngine::kMaxTransfers : static_cast<uint32_t>(transfers);
    limit_[static_cast<uint8_t>(TransferEngine::Direction::Download)] = down < 0 ? 0 : static_cast<uint64_t>(down);
    limit_[static_cast<uint8_t>(TransferEngine::Direction::Upload)] = up < 0 ? 0 : static_cast<uint64_t>(up);
    const int64_t first = sites_->setting(TransferSites::kSettingActiveFirstPort, 0), last = sites_->setting(TransferSites::kSettingActiveLastPort, 0);
    const bool range = first >= kMinActivePort && last <= 65535 && first <= last;
    active_first_ = range ? static_cast<uint16_t>(first) : 0;
    active_last_ = range ? static_cast<uint16_t>(last) : 0;
    if (!sites_->text(TransferSites::kSettingActiveAddress, &active_address_) || !valid_ipv4(active_address_.view())) active_address_.clear();
  }
  apply_settings();
}

// --- Saying things

void TransferClient::say(StringView text) {
  UiGuard lock(this);
  if (log_lines_ >= kMaxLogLines) {
    log_.clear_items();
    const StringView cut = "(Earlier messages were removed.)";
    log_.add_item(&cut, 1, ItemIcon::File);
    log_lines_ = 1;
  }
  const int32_t row = log_.add_item(&text, 1, ItemIcon::File);
  if (row < 0) [[unlikely]] return;
  ++log_lines_;
  log_.select_item(row);   // (which also scrolls to it)
}

void TransferClient::say(StringView pattern, StringView first, StringView second) {
  String text(allocator());
  if (format_message(&text, pattern, first, second)) say(text.view());
}

void TransferClient::notify(NoticeKind kind, StringView text, StringView about) {
  static_cast<void>(NoticeDialog::post(notices_, manager(), kind, text, about.empty() ? StringView("File Transfer") : about));
}

void TransferClient::fail(StringView pattern, StringView name, Status status) {
  String text(allocator());
  if (!describe_failure(&text, pattern, name, status)) [[unlikely]] return;
  say(text.view());
  notify(NoticeKind::Error, text.view());
}

void TransferClient::about() {
  notify(NoticeKind::Information,
         "File Transfer copies files between this computer and a server, over SFTP (SSH), FTP over TLS, or plain FTP. It is part of TheoryCraftOS.", "About File Transfer");
}

// --- Paths

bool TransferClient::full_path(PaneId pane, StringView folder, String* out) const {
  if (pane == kLocal) return out->assign(folder);
  if (remote_root_.empty()) return false;
  return out->assign(remote_root_.view()) && (folder.equals("/") || out->append(folder));
}

bool TransferClient::item_path(PaneId pane, StringView name, String* out) const {
  String folder(allocator());
  return full_path(pane, panes_[pane].folder.view(), &folder) && TransferEngine::join_path(folder.view(), name, out);
}

// A path of the file system as the user knows it: a server's without the folder the server is mounted at.
bool TransferClient::display_path(StringView path, String* out) const {
  const StringView root = remote_root_.view();
  if (!root.empty() && path.starts_with(root) && (path.size() == root.size() || path[root.size()] == '/')) {
    const StringView rest = path.substr(root.size());
    return out->assign(rest.empty() ? StringView("/") : rest);
  }
  return out->assign(path);
}

const filesystem::DirectoryEntry* TransferClient::entry_at(PaneId pane, int32_t row) const {
  const Pane& p = panes_[pane];
  if (!p.shown || row < 0) return nullptr;
  const int64_t index = int64_t{row} - (p.has_parent ? 1 : 0);
  if (index < 0 || static_cast<uint64_t>(index) >= p.shown->entries.count()) return nullptr;
  return &p.shown->entries[static_cast<uint64_t>(index)];
}

uint32_t TransferClient::selected_count(PaneId pane) const {
  const Pane& p = panes_[pane];
  uint32_t count = 0;
  for (uint32_t row = 0; row < p.list.item_count(); ++row) count += p.list.is_selected(row) && entry_at(pane, static_cast<int32_t>(row)) != nullptr;
  return count;
}

TransferClient::PaneId TransferClient::active_pane() const {
  for (uint8_t id = 0; id < kPaneCount; ++id)
    if (panes_[id].list.focused() || panes_[id].path.focused()) last_active_ = static_cast<PaneId>(id);
  return last_active_;
}

// --- The two sides

void TransferClient::clear_pane(PaneId pane) {
  Pane& p = panes_[pane];
  p.list.clear_items();
  p.shown = UniquePointer<TransferEngine::Result>();
  p.list_id = 0;
  p.has_parent = false;
  p.mirrored = false;
  p.rename_after = false;
  p.reselect.clear();
  static_cast<void>(p.folder.assign("/"));
  p.path.set_text(pane == kLocal && fs_ ? StringView("/") : StringView());
}

// "rwxr-xr-x", with s and t where the special bits are set, as ls shows it.
bool TransferClient::format_mode(uint16_t mode, String* out) {
  char text[9];
  static constexpr char kLetters[3] = {'r', 'w', 'x'};
  for (uint32_t i = 0; i < 9; ++i) text[i] = (mode >> (8 - i)) & 1 ? kLetters[i % 3] : '-';
  // setuid, setgid and sticky take the place of the x of the owner, the group and the others.
  static constexpr char kSet[3] = {'s', 's', 't'}, kUnset[3] = {'S', 'S', 'T'};
  for (uint32_t i = 0; i < 3; ++i)
    if ((mode >> (11 - i)) & 1) text[i * 3 + 2] = text[i * 3 + 2] == 'x' ? kSet[i] : kUnset[i];
  return out->assign(StringView(text, 9));
}

void TransferClient::fill(PaneId pane) {
  Pane& p = panes_[pane];
  p.list.clear_items();
  p.has_parent = !p.folder.view().equals("/");
  const uint32_t columns = p.list.column_count();
  if (p.has_parent) {
    const StringView cells[] = {"..", "", "Parent Folder", "", "", ""};
    p.list.add_item(cells, columns, ItemIcon::Folder);
  }
  int32_t choose = -1;
  if (p.shown) {
    String size(allocator()), type(allocator()), time(allocator()), mode(allocator());
    for (const filesystem::DirectoryEntry& entry : p.shown->entries.view()) {
      const bool folder = entry.type == filesystem::NodeType::Directory;
      size.clear();
      time.clear();
      mode.clear();
      if (!folder) static_cast<void>(format_size(entry.size, &size));
      if (entry.modified) static_cast<void>(format_unix_time(entry.modified, &time));
      if (pane == kRemote && entry.unix_mode_known) static_cast<void>(format_mode(entry.unix_mode, &mode));
      static_cast<void>(describe_entry_type(entry, &type));
      // (this computer's side has no Permissions column: its fifth cell is the comparison, which apply_compare() fills)
      const StringView cells[] = {entry.name.view(), size.view(), type.view(), time.view(), pane == kRemote ? mode.view() : StringView(), StringView()};
      const int32_t row = p.list.add_item(cells, columns, folder ? ItemIcon::Folder : ItemIcon::File);
      if (row >= 0 && !p.reselect.empty() && entry.name.view().equals(p.reselect.view())) choose = row;
    }
  }
  p.path.set_text(p.folder.view());
  if (choose >= 0) {
    p.list.select_item(choose);
    if (p.rename_after) {
      if (Window* win = window()) win->set_focus(&p.list);
      static_cast<void>(p.list.begin_rename());
    }
  }
  p.reselect.clear();
  p.rename_after = false;
  if (compare_) apply_compare();
  update_commands();
}

bool TransferClient::navigate(PaneId pane, StringView folder) {
  Busy busy(this);
  UiGuard lock(this);
  Pane& p = panes_[pane];
  if (!fs_ || (pane == kRemote && session_ == Session::Disconnected)) return false;
  p.mirrored = false;
  String full(allocator());
  if (!normalize_folder(folder, &p.wanted) || !full_path(pane, p.wanted.view(), &full)) [[unlikely]] return false;
  p.list_id = engine_.list(pane, full.view());
  if (!p.list_id) [[unlikely]] {
    say("Too much is waiting to be done already. Try again in a moment.");
    return false;
  }
  return true;
}

void TransferClient::refresh(PaneId pane) {
  Pane& p = panes_[pane];
  if (pane == kRemote && session_ != Session::Connected) return;
  // (what is chosen stays chosen, if it is still there)
  if (p.reselect.empty())
    if (const filesystem::DirectoryEntry* entry = entry_at(pane, p.list.selected_item())) static_cast<void>(p.reselect.assign(entry->name.view()));
  String folder(allocator());
  if (folder.assign(p.folder.view())) static_cast<void>(navigate(pane, folder.view()));
}

bool TransferClient::go_up(PaneId pane) {
  Pane& p = panes_[pane];
  const StringView folder = p.folder.view();
  if (folder.size() <= 1 || !usable(pane)) return false;
  const uint64_t slash = folder.rfind('/');
  String parent(allocator());
  // (the folder that is left is the one chosen in its parent)
  if (!parent.assign(slash == 0 || slash == StringView::npos ? StringView("/") : folder.first(slash)) || !p.reselect.assign(last_component(folder))) [[unlikely]] return false;
  if (!navigate(pane, parent.view())) return false;
  if (sync_ && !mirroring_) mirror_step(pane, StringView());
  return true;
}

void TransferClient::path_entered(PaneId pane) {
  String folder(allocator());
  if (!folder.assign(panes_[pane].path.text())) [[unlikely]] return;
  if (navigate(pane, folder.view()))
    if (Window* win = window()) win->set_focus(&panes_[pane].list);
}

void TransferClient::activated(PaneId pane) {
  Busy busy(this);
  UiGuard lock(this);
  Pane& p = panes_[pane];
  last_active_ = pane;
  const int32_t row = p.list.selected_item();
  if (p.has_parent && row == 0) {
    static_cast<void>(go_up(pane));
    return;
  }
  const filesystem::DirectoryEntry* entry = entry_at(pane, row);
  if (!entry) return;
  if (entry->type == filesystem::NodeType::Directory) {
    String folder(allocator());
    String name(allocator());   // (the entry goes away with the list that navigate() replaces)
    if (name.assign(entry->name.view()) && TransferEngine::join_path(p.folder.view(), name.view(), &folder) && navigate(pane, folder.view()) && sync_) mirror_step(pane, name.view());
    return;
  }
  // A file goes to the other side, as the Upload and Download commands send it.
  if (session_ != Session::Connected) {
    say("Connect to a server to transfer files.");
    return;
  }
  if (queue_row(pane, *entry)) {
    say(pane == kLocal ? "\"%1\" was added to the queue to be uploaded." : "\"%1\" was added to the queue to be downloaded.", entry->name.view());
    engine_.set_processing(true);
  }
}

bool TransferClient::select_all() {
  PaneId pane = active_pane();
  Pane& p = panes_[pane];
  if (!p.list.item_count()) return false;
  p.list.select_all();
  update_commands();
  return true;
}

bool TransferClient::new_folder() {
  Busy busy(this);
  UiGuard lock(this);
  const PaneId pane = active_pane();
  Pane& p = panes_[pane];
  if (!usable(pane)) return false;
  // "New Folder", or the first "New Folder (n)" that is not there.
  String name(allocator()), full(allocator());
  for (uint32_t number = 1;; ++number) {
    if (!(number == 1 ? name.assign("New Folder") : TransferEngine::numbered_name("New Folder", number, &name))) [[unlikely]] return false;
    bool taken = false;
    for (const filesystem::DirectoryEntry& entry : p.shown->entries.view()) taken |= entry.name.view().equals_ignore_case(name.view());
    if (!taken) break;
  }
  if (!item_path(pane, name.view(), &full) || !p.reselect.assign(name.view())) [[unlikely]] return false;
  p.rename_after = true;
  return engine_.make_folder(pane, full.view()) != 0;
}

bool TransferClient::rename_selected() {
  UiGuard lock(this);
  const PaneId pane = active_pane();
  Pane& p = panes_[pane];
  if (!usable(pane) || p.list.selection_count() != 1 || !entry_at(pane, p.list.selected_item())) return false;
  if (Window* win = window()) win->set_focus(&p.list);
  return p.list.begin_rename();
}

void TransferClient::renamed(PaneId pane) {
  Busy busy(this);
  UiGuard lock(this);
  Pane& p = panes_[pane];
  const filesystem::DirectoryEntry* entry = entry_at(pane, p.list.renamed_item());
  if (!entry) {
    refresh(pane);   // (".." took a name: the list shows the folder again)
    return;
  }
  String name(allocator()), from(allocator()), to(allocator());
  if (!name.assign(p.list.renamed_text().trimmed())) [[unlikely]] return;
  if (name.view().equals(entry->name.view())) return;
  if (!valid_name(name.view())) {
    notify(NoticeKind::Error, "A name cannot be empty, cannot be \".\" or \"..\" and cannot have a slash in it.");
    refresh(pane);
    return;
  }
  if (!item_path(pane, entry->name.view(), &from) || !item_path(pane, name.view(), &to) || !p.reselect.assign(name.view())) [[unlikely]] return;
  if (!engine_.rename(pane, from.view(), to.view())) refresh(pane);
}

bool TransferClient::ask_delete() {
  UiGuard lock(this);
  const PaneId pane = active_pane();
  const Pane& p = panes_[pane];
  const uint32_t count = selected_count(pane);
  if (!usable(pane) || !count || !manager() || ask_.showing()) return false;
  String line(allocator()), number(allocator());
  if (count == 1) {
    const filesystem::DirectoryEntry* entry = nullptr;
    for (uint32_t row = 0; row < p.list.item_count() && !entry; ++row)
      if (p.list.is_selected(row)) entry = entry_at(pane, static_cast<int32_t>(row));
    if (!entry || !format_message(&line, pane == kRemote ? "Delete \"%1\" from the server?" : "Delete \"%1\"?", entry->name.view())) [[unlikely]] return false;
  } else if (!number_text(count, &number) || !format_message(&line, pane == kRemote ? "Delete these %1 items from the server?" : "Delete these %1 items?", number.view())) [[unlikely]] {
    return false;
  }
  ask_.set_texts("File Transfer", line.view(), "A folder is deleted with everything in it. This cannot be undone.", "Delete", "Cancel");
  ask_.set_default_choice(MessageDialog::Choice::Decline);
  ask_.on_result({&call<&TransferClient::answered>, this});
  pending_ = Pending::Delete;
  pending_pane_ = pane;
  return ask_.show(*manager());
}

void TransferClient::delete_now() {
  const PaneId pane = pending_pane_;
  const Pane& p = panes_[pane];
  if (!usable(pane)) return;
  String full(allocator());
  for (uint32_t row = 0; row < p.list.item_count(); ++row) {
    const filesystem::DirectoryEntry* entry = p.list.is_selected(row) ? entry_at(pane, static_cast<int32_t>(row)) : nullptr;
    if (!entry || !item_path(pane, entry->name.view(), &full)) continue;
    if (!engine_.remove_path(pane, full.view())) [[unlikely]] {
      say("Too much is waiting to be done already: not everything was deleted.");
      break;
    }
  }
}

void TransferClient::answered() {
  Busy busy(this);
  UiGuard lock(this);
  const Pending what = pending_;
  pending_ = Pending::None;
  // The keyboard goes back to the list the question was about (Delete), so that the next key is the list's again.
  if (what == Pending::Delete)
    if (Window* win = window()) win->set_focus(&panes_[pending_pane_].list);
  if (!ask_.accepted()) {
    if (what == Pending::PlainFtp) {
      waiting_password_.clear();
      say("Not connected.");
    }
    return;
  }
  switch (what) {
    case Pending::Delete: delete_now(); break;
    case Pending::PlainFtp: start_waiting(); break;
    case Pending::Close:
      engine_.set_processing(false);
      close_confirmed_ = true;
      close();
      break;
    case Pending::ResetVault:
      if (sites_ && sites_->reset_vault()) {
        say("All saved passwords were forgotten, and the master password with them.");
        if (form_.showing()) form_.close();
      } else {
        notify(NoticeKind::Error, "The saved passwords could not be removed.");
      }
      break;
    case Pending::AgentRemoveAll:
      if (access_) access_->agent_remove_all();
      agent_dialog_.set_message("All keys were removed from the key agent.");
      say("All keys were removed from the key agent.");
      refresh_agent_keys();
      break;
    case Pending::UploadEdit:
      for (const Edit& edit : edits_.view())
        if (edit.serial == edit_asking_) {
          if (engine_.add(TransferEngine::Direction::Upload, edit.local.view(), edit.remote.view(), false, edit.size, static_cast<int32_t>(IfExists::Overwrite))) {
            say("\"%1\" was added to the queue to be uploaded.", last_component(edit.remote.view()));
            engine_.set_processing(true);
          } else {
            say("The queue is full: \"%1\" was not uploaded.", last_component(edit.remote.view()));
          }
        }
      break;
    case Pending::None: break;
  }
}

// --- The connection

bool TransferClient::connect_quick() {
  Busy busy(this);
  UiGuard lock(this);
  Site site(allocator());
  String password(allocator());
  const StringView text = host_.text().trimmed();
  auto refuse = [&](StringView why, Control& where) {
    // (the box to put right first: the notice then takes the keyboard, and gives it back there)
    if (Window* win = window()) win->set_focus(&where);
    say(why);
    notify(NoticeKind::Error, why);
    return false;
  };
  if (text.empty()) return refuse("Type the server's name or address in the Host box.", host_);
  const int32_t protocol = protocol_.selected_index();
  site.protocol = static_cast<SiteProtocol>(protocol >= 0 && static_cast<uint32_t>(protocol) < kSiteProtocolCount ? protocol : 0);
  // A whole address (sftp://user@host:port/folder) says everything itself; the other boxes then only add what it leaves out.
  if (text.contains("://") || text.contains('@') || text.starts_with('[')) {
    if (!TransferSites::parse_address(text, &site, &password)) return refuse("The Host box does not hold a server's name or an address such as sftp://user@files.example.org.", host_);
    protocol_.set_selected_index(static_cast<int32_t>(site.protocol));
  } else if (!site.host.assign(text)) [[unlikely]] {
    return false;
  }
  if (!user_.text().trimmed().empty() && !site.user.assign(user_.text().trimmed())) [[unlikely]] return false;
  if (!password_box_.text().empty() && !password.assign(password_box_.text())) [[unlikely]] return false;
  const StringView port = port_.text().trimmed();
  if (!port.empty()) {
    uint64_t number = 0;
    if (!port.parse_uint(&number) || number == 0 || number > 65535) return refuse("The port must be a number from 1 to 65535, or empty for the usual one.", port_);
    site.port = static_cast<uint16_t>(number);
  }
  // Nobody named: FTP signs in as "anonymous"; an SSH server is asked who it wants.
  site.logon = site.user.empty() && site.protocol != SiteProtocol::Sftp ? SiteLogon::Anonymous : SiteLogon::AskPassword;
  password_box_.set_text(StringView());   // (it has been taken; it does not stay on the screen)
  return connect(site, password.view());
}

bool TransferClient::connect(const Site& site, StringView password) {
  Busy busy(this);
  UiGuard lock(this);
  auto refuse = [&](StringView why) {
    say(why);
    notify(NoticeKind::Error, why);
    return false;
  };
  if (!fs_ || !access_) return refuse("There is no network to connect with.");
  if (!TransferSites::valid_host(site.host.view())) return refuse("The host is not a server's name or address, such as files.example.org.");
  if (!TransferSites::valid_user(site.user.view())) return refuse("The user name has characters in it that a user name cannot have.");
  if (!TransferSites::valid_folder(site.remote_folder.view())) return refuse("The folder on the server must start with a slash, such as /home/me.");
  if (!waiting_site_.assign(site) || !waiting_password_.assign(password)) [[unlikely]] return false;
  // Plain FTP shows everything to whoever is on the way; that is asked about before a name and a password go out.
  if (site.protocol == SiteProtocol::FtpPlain && site.logon != SiteLogon::Anonymous) {
    if (!manager() || ask_.showing()) return false;
    ask_.set_texts("File Transfer", "FTP without TLS sends your password and your files unprotected.", "Anyone on the network between here and the server can read them. Connect anyway?",
                   "Connect", "Cancel");
    ask_.set_default_choice(MessageDialog::Choice::Decline);
    ask_.on_result({&call<&TransferClient::answered>, this});
    pending_ = Pending::PlainFtp;
    return ask_.show(*manager());
  }
  start_waiting();
  return true;
}

void TransferClient::start_waiting() {
  if (session_ != Session::Disconnected) drop_session(true);
  forget_login();
  if (!site_.assign(waiting_site_) || !user_name_.assign(site_.user.view()) || !password_.assign(waiting_password_.view())) [[unlikely]] return;
  waiting_password_.clear();
  has_login_ = !user_name_.empty() && !password_.empty();
  if (!site_.local_folder.empty()) static_cast<void>(navigate(kLocal, site_.local_folder.view()));
  begin_connect();
}

bool TransferClient::reconnect() {
  Busy busy(this);
  UiGuard lock(this);
  if (site_.host.empty() || !fs_ || !access_) return false;
  if (session_ != Session::Disconnected) {
    // (the password stays: the same user comes back)
    engine_.set_processing(false);
    session_ = Session::Disconnected;
  }
  begin_connect();
  return true;
}

// What a connection was made with goes when the connection does: passwords, the key, the answers to the server's questions.
void TransferClient::forget_login() {
  passphrase_.clear();
  proxy_password_.clear();
  wipe(key_bytes_);
  wipe(cert_bytes_);
  skip_vault_ = false;
  kernel::ScopedMutex lock(prompt_mutex_);
  stash_.clear();
  banners_.clear();
}

uint32_t TransferClient::connection_limit() const {
  if (site_.connections) return site_.connections;
  // One more than the files that move at once, so that looking into a folder does not wait for a transfer.
  return transfers_ + 1 > TransferSites::kMaxConnections ? TransferSites::kMaxConnections : transfers_ + 1;
}

void TransferClient::apply_settings() {
  const uint32_t limit = connection_limit(), spare = limit > 1 ? limit - 1 : 1;
  engine_.set_max_transfers(transfers_ < spare ? transfers_ : spare);
  engine_.set_speed_limit(TransferEngine::Direction::Download, limit_[static_cast<uint8_t>(TransferEngine::Direction::Download)]);
  engine_.set_speed_limit(TransferEngine::Direction::Upload, limit_[static_cast<uint8_t>(TransferEngine::Direction::Upload)]);
}

// Reads the site's key file into key_bytes_. False (said why) if it cannot be read.
Status TransferClient::read_small_file(StringView path, ByteBuffer* out) {
  wipe(*out);
  if (!fs_) return Status::NotFound;
  UniquePointer<filesystem::IFile> file;
  Status status = fs_->open_file(path, filesystem::OpenMode::Read, &file);
  if (status == Status::Ok && (file->size() > kMaxKeyFileBytes || file->size() == 0)) status = Status::Corrupt;   // (no key is that large, or empty)
  if (status == Status::Ok) {
    const uint64_t size = file->size();
    uint64_t got = 0;
    if (!out->put_zeros(size)) [[unlikely]] status = Status::OutOfMemory;
    else status = file->read(0, out->writable_view(), &got);
    if (status == Status::Ok && got != size) status = Status::Corrupt;
  }
  if (status != Status::Ok) wipe(*out);
  return status;
}

// The certificate that goes with a key lies beside it as "<key file>-cert.pub", as OpenSSH keeps it. None there: `out` is left empty.
static bool certificate_path(StringView key, String* out) { return out->assign(key) && out->append("-cert.pub"); }

bool TransferClient::load_key() {
  const Status status = read_small_file(site_.key_file.view(), &key_bytes_);
  if (status != Status::Ok) {
    fail("The key file \"%1\" could not be read because %2.", site_.key_file.view(), status);
    return false;
  }
  String beside(allocator());
  filesystem::DirectoryEntry entry;
  wipe(cert_bytes_);
  if (certificate_path(site_.key_file.view(), &beside) && fs_->stat(beside.view(), &entry) == Status::Ok && entry.type != filesystem::NodeType::Directory) {
    const Status read = read_small_file(beside.view(), &cert_bytes_);
    if (read != Status::Ok) {
      fail("The certificate \"%1\" could not be read because %2.", beside.view(), read);
      wipe(key_bytes_);
      return false;
    }
  }
  return true;
}

void TransferClient::begin_connect() {
  Busy busy(this);
  clear_pane(kRemote);
  session_ = Session::Connecting;
  home_id_ = 0;
  String address(allocator());
  static_cast<void>(TransferSites::describe_address(site_, &address));
  if (!TransferSites::server_folder(site_, &remote_root_)) [[unlikely]] {
    drop_session(false);
    return;
  }
  // The server's identity is asked about before anything is sent to it, the first time too.
  network::HostTrust* trust = access_->trust();
  if (!access_->trust_key(site_, &trust_key_)) trust_key_.clear();
  if (trust && !trust_key_.empty() && !trust->ask_first(trust_key_.view())) [[unlikely]] {
    say("There is not enough memory to connect.");
    drop_session(false);
    return;
  }
  // Passwords that are kept come out of the vault, which the master password opens.
  if (sites_ && site_.id && !skip_vault_) {
    const bool wants_password = site_.logon == SiteLogon::SavedPassword && !has_login_ && sites_->has_secret(site_.id, SecretKind::Password);
    const bool wants_proxy = site_.proxy != SiteProxy::None && !site_.proxy_user.empty() && proxy_password_.empty() && sites_->has_secret(site_.id, SecretKind::ProxyPassword);
    if (wants_password || wants_proxy) {
      if (!sites_->unlocked()) {
        ask_unlock(kUnlockForConnect);
        update_commands();
        update_status();
        return;
      }
      if (wants_password && sites_->secret(site_.id, SecretKind::Password, &password_)) has_login_ = !user_name_.empty();
      if (wants_proxy) static_cast<void>(sites_->secret(site_.id, SecretKind::ProxyPassword, &proxy_password_));
    }
  }
  if (site_.logon == SiteLogon::KeyFile && key_bytes_.size() == 0 && !key_refused_ && !load_key()) {
    drop_session(false);
    return;
  }
  TransferLogin login;
  if (site_.logon == SiteLogon::Anonymous) {
    login.user = "anonymous";
    login.password = "anonymous@";
    login.has_login = true;
  } else {
    login.user = user_name_.view();
    login.password = password_.view();
    // (a key or the server's own questions sign somebody in without a password)
    login.has_login = has_login_ || (site_logon_needs_sftp(site_.logon) && !user_name_.empty());
  }
  login.key_file = key_bytes_.view();
  login.certificate = cert_bytes_.view();
  login.use_agent = site_.logon == SiteLogon::Agent;
  login.active_address = active_address_.view();
  login.active_first_port = active_first_;
  login.active_last_port = active_last_;
  if (login.use_agent) {
    // With no key in the agent there is nothing to sign in with: said before anything is sent.
    List<TransferAgentKey> keys(allocator());
    if (!access_->agent_available() || !access_->agent_keys(&keys) || keys.count() == 0) {
      const StringView why = "The key agent holds no keys. Add one with File > Key Agent, then connect again.";
      say(why);
      notify(NoticeKind::Error, why);
      drop_session(false);
      return;
    }
  }
  login.passphrase = passphrase_.view();
  login.proxy_password = proxy_password_.view();
  login.connections = connection_limit();
  login.prompter = this;
  {
    kernel::ScopedMutex lock(prompt_mutex_);
    replay_round_ = 0;
    if (!home_site_.assign(site_)) [[unlikely]] {
      drop_session(false);
      return;
    }
  }
  apply_settings();
  __atomic_store_n(&expecting_prompt_, true, __ATOMIC_RELEASE);
  const Status status = access_->sign_in(site_, login);
  if (status == Status::LoginRequired || status == Status::LoginFailed) {
    if (status == Status::LoginFailed) passphrase_.clear();
    ask_passphrase(status == Status::LoginFailed);
    update_commands();
    update_status();
    return;
  }
  if (status != Status::Ok) {
    if (key_bytes_.size() != 0) fail("The key file \"%1\" cannot be used because %2.", site_.key_file.view(), status);
    else fail("The connection to %1 could not be set up because %2. Look at Edit > Settings.", address.view(), status);
    drop_session(false);
    return;
  }
  say("Connecting to %1...", address.view());
  // A site that names no folder starts where the server puts the user.
  if (site_.remote_folder.empty()) {
    home_id_ = engine_.call(kRemote, remote_root_.view(), &TransferClient::home_call, this);
    if (!home_id_) drop_session(false);
  } else if (!navigate(kRemote, site_.remote_folder.view())) {
    drop_session(false);
  }
  update_commands();
  update_status();
}

// On a worker of the engine: asks the server where the user starts.
Status TransferClient::home_call(void* self, StringView, String* other) {
  auto* client = static_cast<TransferClient*>(self);
  Site site(client->allocator());
  {
    kernel::ScopedMutex lock(client->prompt_mutex_);
    if (!site.assign(client->home_site_)) [[unlikely]] return Status::OutOfMemory;
  }
  ITransferAccess* access = client->access_;
  return access ? access->home_folder(site, other) : Status::Unsupported;
}

void TransferClient::drop_session(bool say_so) {
  if (session_ == Session::Disconnected) return;
  engine_.set_processing(false);
  __atomic_store_n(&expecting_prompt_, false, __ATOMIC_RELEASE);
  cancel_prompt();
  if (access_) {
    access_->sign_out(site_);
    // A server nobody answered about is not left waiting for an answer: other programs reach it as they did before.
    if (network::HostTrust* trust = access_->trust(); trust && !trust_key_.empty()) trust->stop_asking(trust_key_.view());
  }
  session_ = Session::Disconnected;
  home_id_ = 0;
  remove_edits();
  clear_pane(kRemote);
  password_.clear();
  has_login_ = false;
  key_refused_ = false;
  forget_login();
  if (sync_) {
    sync_ = false;
    say("Synchronized browsing was turned off.");
  }
  if (compare_) apply_compare();
  set_title("File Transfer");
  if (say_so) say("Disconnected from %1.", site_.host.view());
  update_commands();
  update_status();
}

void TransferClient::disconnect() {
  Busy busy(this);
  UiGuard lock(this);
  drop_session(true);
}

void TransferClient::save_known_hosts() {
  network::HostTrust* trust = access_ ? access_->trust() : nullptr;
  if (sites_ && trust && !sites_->save_known_hosts(*trust)) say("The server's identity could not be saved: it will be asked about again next time.");
}

void TransferClient::connect_answered(const TransferEngine::Result& result) {
  {
    // The server asked something where nobody could wait for the answer: it is asked now, and the connection is made again with it.
    bool asked = false;
    {
      kernel::ScopedMutex lock(prompt_mutex_);
      asked = prompt_state_ == PromptState::Waiting && !prompt_blocking_;
    }
    if (asked) {
      show_prompts();
      return;
    }
  }
  const bool own_way = site_logon_needs_sftp(site_.logon);
  switch (result.status) {
    case Status::UntrustedHost: ask_identity(); return;
    case Status::LoginRequired:
      if (own_way) break;
      ask_login(false);
      return;
    case Status::LoginFailed:
      if (site_.logon == SiteLogon::Interactive || site_.logon == SiteLogon::Agent) break;
      ask_login(true);
      return;
    default: break;
  }
  if (own_way && (result.status == Status::LoginRequired || result.status == Status::LoginFailed)) {
    const StringView why = site_.logon == SiteLogon::KeyFile ? StringView("The server did not let \"%1\" sign in with the key.")
                           : site_.logon == SiteLogon::Agent ? StringView("The server did not let \"%1\" sign in with a key of the key agent.")
                                                             : StringView("The server did not accept the answers of \"%1\".");
    String text(allocator());
    if (format_message(&text, why, user_name_.view())) {
      say(text.view());
      notify(NoticeKind::Error, text.view());
    }
    drop_session(false);
    return;
  }
  fail("The connection to \"%1\" failed because %2.", site_.host.view(), result.status);
  drop_session(false);
}

void TransferClient::ask_identity() {
  network::HostTrust* trust = access_ ? access_->trust() : nullptr;
  uint8_t fingerprint[network::HostTrust::kFingerprintSize] = {};
  bool changed = false;
  if (!trust || trust_key_.empty() || !manager() || !trust->pending(trust_key_.view(), fingerprint, &changed) ||
      !identity_.show(*manager(), site_.host.view(), fingerprint, site_.protocol == SiteProtocol::Sftp, changed, {&call<&TransferClient::identity_answered>, this})) {
    fail("The connection to \"%1\" failed because %2.", site_.host.view(), Status::UntrustedHost);
    drop_session(false);
  }
}

void TransferClient::identity_answered() {
  Busy busy(this);
  UiGuard lock(this);
  if (session_ != Session::Connecting) return;
  network::HostTrust* trust = access_ ? access_->trust() : nullptr;
  if (!identity_.accepted() || !trust || !trust->confirm(trust_key_.view())) {
    say("Not connected: the identity of %1 was not accepted.", site_.host.view());
    drop_session(false);
    return;
  }
  say("The identity of %1 was accepted.", site_.host.view());
  save_known_hosts();
  begin_connect();
}

void TransferClient::ask_login(bool refused) {
  String server(allocator());
  static_cast<void>(TransferSites::server_name(site_, &server));
  const StringView note = refused && site_.logon == SiteLogon::KeyFile ? StringView("The server did not accept the key. A password can sign in instead.")
                          : refused ? StringView("The user name or password was not accepted.")
                                  : site_is_encrypted(site_.protocol) ? StringView() : StringView("The password is sent without encryption.");
  if (!manager() || !credentials_.show(*manager(), server.view(), note, user_name_.view(), {&call<&TransferClient::login_answered>, this})) {
    fail("The connection to \"%1\" failed because %2.", site_.host.view(), refused ? Status::LoginFailed : Status::LoginRequired);
    drop_session(false);
  }
}

void TransferClient::login_answered() {
  Busy busy(this);
  UiGuard lock(this);
  if (session_ != Session::Connecting) return;
  if (!credentials_.accepted() || !user_name_.assign(credentials_.user()) || !password_.assign(credentials_.password())) {
    credentials_.clear();
    say("Not connected: nobody signed in.");
    drop_session(false);
    return;
  }
  credentials_.clear();
  has_login_ = true;
  if (site_.logon == SiteLogon::KeyFile) {   // (the key was refused: it is not offered again)
    key_refused_ = true;
    wipe(key_bytes_);
  }
  site_.logon = SiteLogon::AskPassword;
  begin_connect();
}

void TransferClient::show_site_manager() {
  UiGuard lock(this);
  if (!sites_ || !manager()) {
    notify(NoticeKind::Error, "There is nowhere to keep sites.");
    return;
  }
  static_cast<void>(site_manager_.show(*manager(), *sites_, {&call<&TransferClient::sites_closed>, this}));
}

void TransferClient::sites_closed() {
  if (!site_manager_.connect_requested() || !sites_) return;
  Site site(allocator());
  if (sites_->get(site_manager_.site_id(), &site)) static_cast<void>(connect(site, StringView()));
}

// --- Passwords that are kept, and other questions of a sign-in

void TransferClient::ask_unlock(Purpose purpose) {
  if (!manager() || form_.showing()) return;
  const FormDialog::Row rows[] = {{"Master password:", StringView(), true, TransferSites::kMaxSecretBytes}};
  form_.set_extra(StringView(), {});
  form_.set_purpose(purpose);
  static_cast<void>(form_.show(*manager(), "Master Password", "Your saved passwords are locked.", "Type your master password to use them.", StringView(), rows, 1, "Unlock",
                               Handler::immediate(&call<&TransferClient::form_check>, this), {&call<&TransferClient::form_answered>, this}));
}

void TransferClient::show_master_password() {
  UiGuard lock(this);
  if (!sites_ || !manager()) {
    notify(NoticeKind::Error, "There is nowhere to keep passwords.");
    return;
  }
  if (form_.showing()) return;
  const uint32_t most = TransferSites::kMaxSecretBytes;
  if (!sites_->has_master()) {
    const FormDialog::Row rows[] = {{"New master password:", StringView(), true, most}, {"Type it again:", StringView(), true, most}};
    form_.set_extra(StringView(), {});
    form_.set_purpose(kMasterCreate);
    static_cast<void>(form_.show(*manager(), "Master Password", "Choose a master password.", "Saved passwords are encrypted with it. It is asked for once each time",
                                 "File Transfer is started. It cannot be recovered if you forget it.", rows, 2, "OK", Handler::immediate(&call<&TransferClient::form_check>, this),
                                 {&call<&TransferClient::form_answered>, this}));
    return;
  }
  const FormDialog::Row rows[] = {{"Current master password:", StringView(), true, most}, {"New master password:", StringView(), true, most}, {"Type it again:", StringView(), true, most}};
  form_.set_extra("Forget All Saved Passwords...", {&call<&TransferClient::ask_reset_vault>, this});
  form_.set_purpose(kMasterChange);
  static_cast<void>(form_.show(*manager(), "Master Password", "Change the master password.", "Saved passwords stay; they are encrypted with the new one.", StringView(), rows, 3, "Change",
                               Handler::immediate(&call<&TransferClient::form_check>, this), {&call<&TransferClient::form_answered>, this}));
}

// For somebody who forgot the master password: the only way on is to forget what it protects.
void TransferClient::ask_reset_vault() {
  UiGuard lock(this);
  if (!manager() || ask_.showing()) return;
  ask_.set_texts("File Transfer", "Forget all saved passwords?", "The passwords saved for your sites and the master password are removed. This cannot be undone.", "Forget", "Cancel");
  ask_.set_default_choice(MessageDialog::Choice::Decline);
  ask_.on_result({&call<&TransferClient::answered>, this});
  pending_ = Pending::ResetVault;
  static_cast<void>(ask_.show(*manager()));
}

// The Site Manager has passwords to save and the vault is closed.
void TransferClient::sites_need_vault() {
  UiGuard lock(this);
  if (!sites_ || !manager() || form_.showing()) return;
  if (sites_->has_master()) {
    ask_unlock(kUnlockForSites);
    return;
  }
  const uint32_t most = TransferSites::kMaxSecretBytes;
  const FormDialog::Row rows[] = {{"New master password:", StringView(), true, most}, {"Type it again:", StringView(), true, most}};
  form_.set_extra(StringView(), {});
  form_.set_purpose(kMasterCreateForSites);
  static_cast<void>(form_.show(*manager(), "Master Password", "Choose a master password to save passwords under.", "Saved passwords are encrypted with it. It is asked for once each time",
                               "File Transfer is started. It cannot be recovered if you forget it.", rows, 2, "OK", Handler::immediate(&call<&TransferClient::form_check>, this),
                               {&call<&TransferClient::form_answered>, this}));
}

void TransferClient::ask_passphrase(bool wrong) {
  String heading(allocator());
  const FormDialog::Row rows[] = {{"Passphrase:", StringView(), true, TransferSites::kMaxSecretBytes}};
  form_.set_extra(StringView(), {});
  form_.set_purpose(kPassphrase);
  if (!manager() || form_.showing() || !format_message(&heading, "The key \"%1\" is protected by a passphrase.", last_component(site_.key_file.view())) ||
      !form_.show(*manager(), "Key Passphrase", heading.view(), wrong ? StringView("That passphrase did not open the key. Try again.") : StringView(), StringView(), rows, 1, "OK",
                  Handler::immediate(&call<&TransferClient::form_check>, this), {&call<&TransferClient::form_answered>, this})) {
    fail("The key file \"%1\" cannot be used because %2.", site_.key_file.view(), Status::LoginRequired);
    drop_session(false);
  }
}

void TransferClient::show_settings() {
  UiGuard lock(this);
  if (!manager() || form_.showing()) return;
  String transfers(allocator()), down(allocator()), up(allocator()), first(allocator()), last(allocator());
  if (!number_text(transfers_, &transfers) || !number_text(limit_[static_cast<uint8_t>(TransferEngine::Direction::Download)] / 1024, &down) ||
      !number_text(limit_[static_cast<uint8_t>(TransferEngine::Direction::Upload)] / 1024, &up) || (active_first_ && (!number_text(active_first_, &first) || !number_text(active_last_, &last))))
    [[unlikely]] return;
  const FormDialog::Row rows[] = {{"Files transferred at once (1 to 10):", transfers.view(), false, 2},
                                  {"Download limit, in KiB a second:", down.view(), false, 7},
                                  {"Upload limit, in KiB a second:", up.view(), false, 7},
                                  {"FTP active mode, this computer's address:", active_address_.view(), false, 15},
                                  {"FTP active mode, first port:", first.view(), false, 5},
                                  {"FTP active mode, last port:", last.view(), false, 5}};
  form_.set_extra(StringView(), {});
  form_.set_purpose(kSettings);
  static_cast<void>(form_.show(*manager(), "Settings", "How files are transferred:", "A limit of 0 means as fast as the connection allows.",
                               "Leave the active mode boxes empty to have the address and the ports found automatically.", rows, 6, "OK",
                               Handler::immediate(&call<&TransferClient::form_check>, this), {&call<&TransferClient::form_answered>, this}));
}

// OK was chosen in form_: what was typed is looked at, and refused where it cannot be used.
void TransferClient::form_check() {
  UiGuard lock(this);
  auto fresh_master = [&](uint32_t first) {
    if (form_.value(first).size() < kMinMasterBytes) {
      form_.reject("A master password has at least 8 characters.", first);
      return false;
    }
    if (!form_.value(first).equals(form_.value(first + 1))) {
      form_.reject("The two are not the same. Type the new master password again.", first + 1);
      return false;
    }
    return true;
  };
  switch (static_cast<Purpose>(form_.purpose())) {
    case kUnlockForConnect:
    case kUnlockForSites:
      if (!sites_ || !sites_->unlock(form_.value(0))) form_.reject("That is not the master password.", 0);
      break;
    case kMasterCreate:
    case kMasterCreateForSites:
      if (fresh_master(0) && (!sites_ || !sites_->set_master(StringView(), form_.value(0)))) form_.reject("The master password could not be saved.", 0);
      break;
    case kMasterChange:
      if (!sites_ || !sites_->unlock(form_.value(0))) form_.reject("That is not the master password.", 0);
      else if (fresh_master(1) && !sites_->set_master(form_.value(0), form_.value(1))) form_.reject("The master password could not be changed.", 1);
      break;
    case kPassphrase:
      if (form_.value(0).empty()) form_.reject("Type the passphrase of the key.", 0);
      break;
    case kAgentPassphrase:
      if (form_.value(0).empty()) form_.reject("Type the passphrase of the key.", 0);
      break;
    case kPrompts: break;
    case kSettings: {
      uint64_t numbers[3] = {};
      static constexpr StringView kWhy[3] = {"Files transferred at once is a number from 1 to 10.", "The download limit is a number of KiB a second, or 0 for none.",
                                             "The upload limit is a number of KiB a second, or 0 for none."};
      for (uint32_t i = 0; i < 3; ++i) {
        const StringView text = form_.value(i).trimmed();
        const bool good = !text.empty() && text.parse_uint(&numbers[i]) && (i == 0 ? numbers[i] >= 1 && numbers[i] <= TransferEngine::kMaxTransfers : numbers[i] <= kMaxLimitKib);
        if (!good) {
          form_.reject(kWhy[i], i);
          return;
        }
      }
      // Active mode: an address for the server to connect to (behind a router: the router's own, with the ports forwarded), and the ports.
      const StringView address = form_.value(3).trimmed(), first = form_.value(4).trimmed(), last = form_.value(5).trimmed();
      uint64_t first_port = 0, last_port = 0;
      if (!address.empty() && !valid_ipv4(address)) {
        form_.reject("The address is four numbers with dots, such as 203.0.113.7, or empty.", 3);
        return;
      }
      if (first.empty() != last.empty()) {
        form_.reject("Give both the first and the last port, or leave both empty.", first.empty() ? 4 : 5);
        return;
      }
      if (!first.empty()) {
        if (!first.parse_uint(&first_port) || first_port < static_cast<uint64_t>(kMinActivePort) || first_port > 65535) {
          form_.reject("The first port is a number from 1024 to 65535.", 4);
          return;
        }
        if (!last.parse_uint(&last_port) || last_port < first_port || last_port > 65535) {
          form_.reject("The last port is a number from the first port to 65535.", 5);
          return;
        }
      }
      if (!active_address_.assign(address)) [[unlikely]] {
        form_.reject("There is not enough memory to keep the settings.", 3);
        return;
      }
      active_first_ = static_cast<uint16_t>(first_port);
      active_last_ = static_cast<uint16_t>(last_port);
      transfers_ = static_cast<uint32_t>(numbers[0]);
      limit_[static_cast<uint8_t>(TransferEngine::Direction::Download)] = numbers[1] * 1024;
      limit_[static_cast<uint8_t>(TransferEngine::Direction::Upload)] = numbers[2] * 1024;
      apply_settings();
      bool saved = true;
      if (sites_)
        saved = sites_->set_setting(TransferSites::kSettingMaxTransfers, static_cast<int64_t>(numbers[0])) &&
                sites_->set_setting(TransferSites::kSettingDownloadLimit, static_cast<int64_t>(numbers[1] * 1024)) &&
                sites_->set_setting(TransferSites::kSettingUploadLimit, static_cast<int64_t>(numbers[2] * 1024)) &&
                sites_->set_text(TransferSites::kSettingActiveAddress, active_address_.view()) &&
                sites_->set_setting(TransferSites::kSettingActiveFirstPort, active_first_) && sites_->set_setting(TransferSites::kSettingActiveLastPort, active_last_);
      if (!saved) say("The settings are in use, but could not be saved for the next time.");
      break;
    }
  }
}

// form_ closed.
void TransferClient::form_answered() {
  Busy busy(this);
  UiGuard lock(this);
  const bool accepted = form_.accepted();
  switch (static_cast<Purpose>(form_.purpose())) {
    case kUnlockForConnect:
      form_.clear();
      if (session_ != Session::Connecting) break;
      if (!accepted) {
        skip_vault_ = true;
        say("The saved password is not used: the master password was not given.");
      }
      begin_connect();
      break;
    case kUnlockForSites:
    case kMasterCreateForSites:
      form_.clear();
      if (accepted) site_manager_.save_again();
      break;
    case kMasterCreate:
      form_.clear();
      if (accepted) say("The master password was set.");
      break;
    case kMasterChange:
      form_.clear();
      if (accepted) say("The master password was changed.");
      break;
    case kPassphrase: {
      const bool good = accepted && session_ == Session::Connecting && passphrase_.assign(form_.value(0));
      form_.clear();
      if (session_ != Session::Connecting) break;
      if (!good) {
        say("Not connected: the key was not opened.");
        drop_session(false);
        break;
      }
      begin_connect();
      break;
    }
    case kPrompts: {
      prompt_shown_ = false;
      bool again = false, good = accepted && session_ == Session::Connecting;
      {
        kernel::ScopedMutex guard(prompt_mutex_);
        if (prompt_state_ != PromptState::Waiting) good = false;
        if (good) {
          if (prompt_blocking_) {
            prompt_answers_.clear();
            for (uint32_t i = 0; good && i < form_.row_count(); ++i) {
              String text(allocator());
              good = text.assign(form_.value(i)) && prompt_answers_.push_back(util::move(text));
            }
            if (good) prompt_state_ = PromptState::Answered;
          } else {
            for (uint32_t i = 0; good && i < form_.row_count(); ++i) {
              Stashed kept(allocator());
              kept.round = prompt_round_;
              good = kept.text.assign(form_.value(i)) && stash_.push_back(util::move(kept));
            }
            prompt_state_ = PromptState::None;
            again = good;
          }
        }
      }
      form_.clear();
      if (session_ != Session::Connecting) break;
      if (!good) {
        say("Not connected: the server's questions were not answered.");
        drop_session(false);
      } else if (again) {
        begin_connect();
      }
      break;
    }
    case kAgentPassphrase:
      if (accepted) {
        try_agent_key(true);
      } else {
        form_.clear();
        wipe(agent_key_);
        wipe(agent_cert_);
      }
      break;
    case kSettings: break;
  }
  update_commands();
}

// --- The key agent

void TransferClient::refresh_agent_keys() {
  List<TransferAgentKey> keys(allocator());
  if (access_ && access_->agent_keys(&keys)) agent_dialog_.set_keys(keys);
}

void TransferClient::show_key_agent() {
  UiGuard lock(this);
  if (!access_ || !access_->agent_available() || !manager()) {
    notify(NoticeKind::Error, "There is no key agent on this computer.");
    return;
  }
  if (agent_dialog_.showing()) return;
  refresh_agent_keys();
  static_cast<void>(agent_dialog_.show(*manager(), {&call<&TransferClient::agent_closed>, this}));
}

void TransferClient::agent_closed() {
  wipe(agent_key_);
  wipe(agent_cert_);
}

void TransferClient::agent_add_now() {
  UiGuard lock(this);
  if (!manager() || !fs_ || agent_files_.showing()) return;
  static constexpr FileDialog::Filter kFilters[] = {{"All files", "*"}};
  agent_files_.set_notices(notices_);
  static_cast<void>(agent_files_.show(*manager(), FileDialog::Mode::Open, "Add a Private Key", kFilters, 1, filesystem::layout::kDocuments, {&call<&TransferClient::agent_file_picked>, this}));
}

void TransferClient::agent_file_picked() {
  UiGuard lock(this);
  if (!agent_files_.accepted()) return;
  String path(allocator());
  if (path.assign(agent_files_.selected_path())) static_cast<void>(add_agent_key(path.view()));
}

bool TransferClient::add_agent_key(StringView path) {
  UiGuard lock(this);
  if (!access_ || !access_->agent_available() || !agent_path_.assign(path)) return false;
  String text(allocator()), beside(allocator());
  Status status = read_small_file(path, &agent_key_);
  filesystem::DirectoryEntry entry;
  wipe(agent_cert_);
  if (status == Status::Ok && certificate_path(path, &beside) && fs_->stat(beside.view(), &entry) == Status::Ok && entry.type != filesystem::NodeType::Directory)
    status = read_small_file(beside.view(), &agent_cert_);
  if (status != Status::Ok) {
    if (describe_failure(&text, "The key file \"%1\" could not be read because %2.", last_component(path), status)) {
      agent_dialog_.set_message(text.view());
      say(text.view());
    }
    return false;
  }
  try_agent_key(false);
  return true;
}

// Gives the key that was read to the agent, with the passphrase the form holds when it was `asked` for.
void TransferClient::try_agent_key(bool asked) {
  const StringView name = last_component(agent_path_.view());
  String passphrase(allocator()), text(allocator());
  const bool held = !asked || passphrase.assign(form_.value(0));
  if (asked) form_.clear();
  const Status status = held ? access_->agent_add(agent_key_.view(), passphrase.view(), agent_cert_.view(), name) : Status::OutOfMemory;
  passphrase.clear();
  if (status == Status::LoginRequired || status == Status::LoginFailed) {
    // An encrypted key: its passphrase is asked for (again, when that was not it).
    String heading(allocator());
    const FormDialog::Row rows[] = {{"Passphrase:", StringView(), true, TransferSites::kMaxSecretBytes}};
    form_.set_extra(StringView(), {});
    form_.set_purpose(kAgentPassphrase);
    if (manager() && !form_.showing() && format_message(&heading, "The key \"%1\" is protected by a passphrase.", name) &&
        form_.show(*manager(), "Key Passphrase", heading.view(), status == Status::LoginFailed ? StringView("That passphrase did not open the key. Try again.") : StringView(), StringView(),
                   rows, 1, "OK", Handler::immediate(&call<&TransferClient::form_check>, this), {&call<&TransferClient::form_answered>, this}))
      return;
  }
  wipe(agent_key_);
  wipe(agent_cert_);
  bool said = false;
  switch (status) {
    case Status::Ok: said = format_message(&text, "The key \"%1\" was added to the key agent.", name); break;
    case Status::AlreadyExists: said = format_message(&text, "The key agent holds the key \"%1\" already.", name); break;
    case Status::Corrupt: said = format_message(&text, "\"%1\" does not hold a private key, or the key is damaged.", name); break;
    case Status::Unsupported: said = format_message(&text, "\"%1\" holds a kind of key that cannot be used here.", name); break;
    default: said = describe_failure(&text, "The key \"%1\" could not be added because %2.", name, status); break;
  }
  if (said) {
    agent_dialog_.set_message(text.view());
    say(text.view());
  }
  refresh_agent_keys();
}

void TransferClient::agent_remove_now() {
  UiGuard lock(this);
  String print(allocator());
  if (!access_ || !print.assign(agent_dialog_.selected_fingerprint()) || print.empty()) return;
  if (access_->agent_remove(print.view())) {
    agent_dialog_.set_message("The key was removed from the key agent. Its file is as it was.");
    say("A key was removed from the key agent.");
  } else {
    agent_dialog_.set_message("The key could not be removed.");
  }
  refresh_agent_keys();
}

void TransferClient::agent_remove_all_now() {
  UiGuard lock(this);
  if (!manager() || ask_.showing() || !access_) return;
  ask_.set_texts("File Transfer", "Remove all keys from the key agent?", "Programs that sign in with them are asked for a key again. The key files stay as they are.", "Remove All",
                 "Cancel");
  ask_.set_default_choice(MessageDialog::Choice::Decline);
  ask_.on_result({&call<&TransferClient::answered>, this});
  pending_ = Pending::AgentRemoveAll;
  static_cast<void>(ask_.show(*manager()));
}

// --- The server's own questions (ITransferPrompter; on a worker of the engine)

bool TransferClient::answer(StringView name, StringView instruction, const List<TransferPrompt>& prompts, List<String>* answers) {
  answers->clear();
  if (prompts.count() == 0) return true;   // (a round without questions: the server only had something to say)
  if (prompts.count() > FormDialog::kMaxRows) [[unlikely]] return false;
  // Only the connection this window is making is answered for: another program that reaches the same server meanwhile gets no answer here.
  if (!__atomic_load_n(&expecting_prompt_, __ATOMIC_ACQUIRE)) return false;
  // A worker thread waits for the answer. Where the interface's own thread does the engine's work there is nobody to wait: the questions are
  // kept, the sign-in fails, and it is made again with the answers.
  const bool wait = kernel::running() && __atomic_load_n(&in_command_, __ATOMIC_SEQ_CST) == 0;
  {
    kernel::ScopedMutex lock(prompt_mutex_);
    const uint32_t round = replay_round_++;
    uint64_t kept = 0;
    for (const Stashed& stashed : stash_.view()) kept += stashed.round == round;
    if (kept == prompts.count()) {
      for (const Stashed& stashed : stash_.view()) {
        if (stashed.round != round) continue;
        String text(allocator());
        if (!text.assign(stashed.text.view()) || !answers->push_back(util::move(text))) [[unlikely]] return false;
      }
      return true;
    }
    if (prompt_state_ != PromptState::None) return false;   // (one question at a time)
    prompts_.clear();
    for (const TransferPrompt& prompt : prompts.view()) {
      TransferPrompt copy(allocator());
      copy.echo = prompt.echo;
      if (!copy.text.assign(prompt.text.view()) || !prompts_.push_back(util::move(copy))) [[unlikely]] return false;
    }
    if (!prompt_name_.assign(name) || !prompt_instruction_.assign(instruction)) [[unlikely]] return false;
    prompt_round_ = round;
    prompt_blocking_ = wait;
    prompt_state_ = PromptState::Waiting;
  }
  __atomic_store_n(&events_, true, __ATOMIC_SEQ_CST);
  wake();
  if (!wait) return false;
  for (;;) {
    kernel::sleep_us(50000);
    kernel::ScopedMutex lock(prompt_mutex_);
    if (prompt_state_ == PromptState::Waiting) continue;
    const bool answered = prompt_state_ == PromptState::Answered;
    prompt_state_ = PromptState::None;
    if (!answered) return false;
    for (String& text : prompt_answers_.view()) {
      String copy(allocator());
      if (!copy.assign(text.view()) || !answers->push_back(util::move(copy))) [[unlikely]] return false;
    }
    prompt_answers_.clear();
    return true;
  }
}

void TransferClient::banner(StringView text) {
  {
    kernel::ScopedMutex lock(prompt_mutex_);
    String copy(allocator());
    if (banners_.count() >= 8 || !copy.assign(text.size() > 2000 ? text.first(2000) : text) || !banners_.push_back(util::move(copy))) return;
  }
  __atomic_store_n(&events_, true, __ATOMIC_SEQ_CST);
  wake();
}

// Nobody answers any more: a worker that waits goes on without an answer.
void TransferClient::cancel_prompt() {
  kernel::ScopedMutex lock(prompt_mutex_);
  prompt_state_ = prompt_state_ == PromptState::Waiting && prompt_blocking_ ? PromptState::Cancelled : prompt_state_ == PromptState::Answered ? PromptState::Answered : PromptState::None;
  prompt_shown_ = false;
}

void TransferClient::show_prompts() {
  if (prompt_shown_ || form_.showing() || !manager() || session_ != Session::Connecting) return;
  FormDialog::Row rows[FormDialog::kMaxRows];
  String heading(allocator()), note(allocator());
  List<String> labels(allocator());
  uint32_t count = 0;
  {
    kernel::ScopedMutex lock(prompt_mutex_);
    if (prompt_state_ != PromptState::Waiting) return;
    for (const TransferPrompt& prompt : prompts_.view()) {
      String label(allocator());
      if (!label.assign(prompt.text.view().trimmed()) || !labels.push_back(util::move(label))) [[unlikely]] return;
    }
    for (const TransferPrompt& prompt : prompts_.view()) {
      rows[count].label = labels[count].view();
      rows[count].secret = !prompt.echo;
      rows[count].max_length = TransferSites::kMaxSecretBytes;
      ++count;
    }
    static_cast<void>(note.assign(prompt_instruction_.view().trimmed()));
    static_cast<void>(heading.assign(prompt_name_.view().trimmed()));
  }
  // (a server's text may have line breaks; the form shows one line each)
  String* const texts[] = {&heading, &note};
  for (String* text : texts)
    if (const uint64_t end = text->view().find('\n'); end != StringView::npos) text->truncate(end);
  if (heading.empty() && !format_message(&heading, "%1 asks:", site_.host.view())) [[unlikely]] return;
  form_.set_extra(StringView(), {});
  form_.set_purpose(kPrompts);
  prompt_shown_ = form_.show(*manager(), "Sign In", heading.view(), note.view(), StringView(), rows, count, "OK", Handler::immediate(&call<&TransferClient::form_check>, this),
                             {&call<&TransferClient::form_answered>, this});
}

void TransferClient::show_banners() {
  for (;;) {
    String text(allocator());
    {
      kernel::ScopedMutex lock(prompt_mutex_);
      if (banners_.count() == 0 || !text.assign(banners_[0].view())) return;
      banners_.remove_at(0);
    }
    // One line of the log for each line of the server's text.
    StringView rest = text.view();
    uint32_t lines = 0;
    while (!rest.empty() && lines < 12) {
      const uint64_t end = rest.find('\n');
      const StringView line = (end == StringView::npos ? rest : rest.first(end)).trimmed();
      rest = end == StringView::npos ? StringView() : rest.substr(end + 1);
      if (line.empty()) continue;
      say("The server says: %1", line);
      ++lines;
    }
  }
}

// --- Permissions, editing, and looking at both sides together

bool TransferClient::show_properties() {
  UiGuard lock(this);
  const PaneId pane = active_pane();
  const Pane& p = panes_[pane];
  if (!usable(pane) || selected_count(pane) != 1 || p.list.selection_count() != 1) return false;
  const filesystem::DirectoryEntry* entry = entry_at(pane, p.list.selected_item());
  if (!entry || !item_path(pane, entry->name.view(), &properties_path_)) return false;
  if (pane == kLocal && properties_.function) {
    properties_(*this);
    return true;
  }
  // What the list says, as one notice: the type, the size, when it was changed, who may do what, and where it is.
  String type(allocator()), size(allocator()), time(allocator()), mode(allocator()), where(allocator()), text(allocator()), title(allocator());
  const bool folder = entry->type == filesystem::NodeType::Directory;
  if (!describe_entry_type(*entry, &type) || !display_path(properties_path_.view(), &where) || !format_message(&title, "%1 Properties", entry->name.view())) [[unlikely]] return false;
  bool good = format_message(&text, pane == kRemote ? "Type: %1. On the server at %2." : "Type: %1. On this computer at %2.", type.view(), where.view());
  String part(allocator());
  if (good && !folder && format_size(entry->size, &size) && format_message(&part, " Size: %1.", size.view())) good = text.append(part.view());
  if (good && entry->modified && format_unix_time(entry->modified, &time) && format_message(&part, " Changed: %1.", time.view())) good = text.append(part.view());
  if (good && entry->unix_mode_known && format_mode(entry->unix_mode, &mode) && format_message(&part, " Permissions: %1.", mode.view())) good = text.append(part.view());
  if (!good) [[unlikely]] return false;
  notify(NoticeKind::Information, text.view(), title.view());
  return true;
}

bool TransferClient::ask_permissions() {
  UiGuard lock(this);
  const Pane& p = panes_[kRemote];
  if (session_ != Session::Connected || active_pane() != kRemote || !usable(kRemote) || !manager() || permissions_.showing()) return false;
  const filesystem::DirectoryEntry* first = nullptr;
  uint32_t count = 0;
  bool folders = false;
  for (uint32_t row = 0; row < p.list.item_count(); ++row) {
    const filesystem::DirectoryEntry* entry = p.list.is_selected(row) ? entry_at(kRemote, static_cast<int32_t>(row)) : nullptr;
    if (!entry) continue;
    if (!first) first = entry;
    folders |= entry->type == filesystem::NodeType::Directory;
    ++count;
  }
  if (!first) return false;
  return permissions_.show(*manager(), first->name.view(), count, first->unix_mode, first->unix_mode_known, folders, {&call<&TransferClient::permissions_answered>, this});
}

void TransferClient::permissions_answered() {
  Busy busy(this);
  UiGuard lock(this);
  const Pane& p = panes_[kRemote];
  if (Window* win = window()) win->set_focus(&panes_[kRemote].list);
  if (!permissions_.accepted() || session_ != Session::Connected || !usable(kRemote)) return;
  String full(allocator());
  for (uint32_t row = 0; row < p.list.item_count(); ++row) {
    const filesystem::DirectoryEntry* entry = p.list.is_selected(row) ? entry_at(kRemote, static_cast<int32_t>(row)) : nullptr;
    if (!entry || !item_path(kRemote, entry->name.view(), &full)) continue;
    const bool folder = entry->type == filesystem::NodeType::Directory;
    if (!engine_.set_mode(kRemote, full.view(), permissions_.mode(), folder ? permissions_.scope() : TransferEngine::ModeScope::OnlyThis)) [[unlikely]] {
      say("Too much is waiting to be done already: not every item's permissions were changed.");
      break;
    }
  }
}

void TransferClient::toggle_sync() {
  UiGuard lock(this);
  if (!sync_ && (session_ != Session::Connected || !usable(kLocal) || !usable(kRemote))) {
    say("Connect to a server to browse both sides together.");
    return;
  }
  sync_ = !sync_;
  say(sync_ ? "Synchronized browsing is on: a step into a folder, or up, is taken on both sides." : "Synchronized browsing is off.");
  update_commands();
}

// The step one side took (into `name`, or up when it is empty) is taken on the other.
void TransferClient::mirror_step(PaneId from, StringView name) {
  const PaneId other = from == kLocal ? kRemote : kLocal;
  Pane& p = panes_[other];
  bool went = false;
  mirroring_ = true;
  if (name.empty()) {
    went = go_up(other);
  } else {
    String folder(allocator());
    went = usable(other) && TransferEngine::join_path(p.folder.view(), name, &folder) && navigate(other, folder.view());
  }
  mirroring_ = false;
  if (went) p.mirrored = true;
  else sync_failed(other);
}

void TransferClient::sync_failed(PaneId pane) {
  if (!sync_) return;
  sync_ = false;
  const StringView text = pane == kRemote ? StringView("Synchronized browsing was turned off: the server has no such folder next to the one shown.")
                                          : StringView("Synchronized browsing was turned off: this computer has no such folder next to the one shown.");
  say(text);
  notify(NoticeKind::Information, text);
  update_commands();
}

void TransferClient::set_compare_columns() {
  panes_[kLocal].list.set_column_width(kCompareColumnLocal, compare_ ? kCompareWidth : 0);
  panes_[kRemote].list.set_column_width(kCompareColumnRemote, compare_ ? kCompareWidth : 0);
}

void TransferClient::toggle_compare() {
  UiGuard lock(this);
  compare_ = !compare_;
  set_compare_columns();
  apply_compare();
  say(compare_ ? "Each side now says in its Compared column what differs from the other side." : "The folders are no longer compared.");
  update_commands();
}

// Writes into each side's Compared column what the other side has differently (nothing where they agree, or when comparing is off).
void TransferClient::apply_compare() {
  static constexpr StringView kTexts[] = {"", "Only here", "Newer", "Older", "Different size", "Different kind"};
  const bool both = compare_ && panes_[kLocal].shown && panes_[kRemote].shown && session_ == Session::Connected;
  String shown(allocator());
  for (uint8_t id = 0; id < kPaneCount; ++id) {
    Pane& mine = panes_[id];
    if (!mine.shown) continue;
    const Pane& theirs = panes_[id == kLocal ? kRemote : kLocal];
    const uint32_t column = id == kLocal ? kCompareColumnLocal : kCompareColumnRemote;
    uint32_t row = mine.has_parent ? 1 : 0;
    for (const filesystem::DirectoryEntry& entry : mine.shown->entries.view()) {
      uint32_t mark = kSame;
      if (both) {
        const filesystem::DirectoryEntry* match = nullptr;
        for (const filesystem::DirectoryEntry& candidate : theirs.shown->entries.view())
          if (candidate.name.view().equals(entry.name.view())) {
            match = &candidate;
            break;
          }
        const bool folder = entry.type == filesystem::NodeType::Directory;
        if (!match) {
          mark = kOnlyHere;
        } else if (folder != (match->type == filesystem::NodeType::Directory)) {
          mark = 5;
        } else if (!folder) {
          const bool timed = entry.modified && match->modified;
          const bool newer = timed && entry.modified > match->modified + kCompareSlackSeconds, older = timed && match->modified > entry.modified + kCompareSlackSeconds;
          mark = newer ? kNewer : older ? kOlder : entry.size != match->size ? kOtherSize : kSame;
        }
      }
      if (mine.list.item_text(row, column, &shown) && !shown.view().equals(kTexts[mark])) mine.list.set_item_text(row, column, kTexts[mark]);
      ++row;
    }
  }
}

// --- A server's file, opened on this computer

void TransferClient::remove_edit(uint64_t index) {
  const Edit& edit = edits_[index];
  if (fs_) {
    static_cast<void>(fs_->remove(edit.local.view()));
    const uint64_t slash = edit.local.view().rfind('/');
    if (slash != StringView::npos && slash > 0) static_cast<void>(fs_->remove(edit.local.view().first(slash)));
  }
  edits_.remove_at(index);
}

void TransferClient::remove_edits() {
  if (edits_.count() == 0) return;
  while (edits_.count()) remove_edit(edits_.count() - 1);
  say("The copies of the server's files that were open for editing were removed from this computer.");
}

bool TransferClient::edit_selected() {
  Busy busy(this);
  UiGuard lock(this);
  const Pane& p = panes_[kRemote];
  if (session_ != Session::Connected || !usable(kRemote) || !fs_ || active_pane() != kRemote || p.list.selection_count() != 1) return false;
  const filesystem::DirectoryEntry* entry = entry_at(kRemote, p.list.selected_item());
  if (!entry || entry->type == filesystem::NodeType::Directory) return false;
  if (!opener_) {
    say("Nothing on this computer can open \"%1\". Download it instead.", entry->name.view());
    return false;
  }
  Edit edit(allocator());
  if (!item_path(kRemote, entry->name.view(), &edit.remote)) [[unlikely]] return false;
  for (const Edit& open : edits_.view())
    if (open.remote.view().equals(edit.remote.view())) {
      // (it is here already: the copy is shown again)
      if (open.item == 0) static_cast<void>(opener_(opener_context_, open.local.view()));
      return true;
    }
  if (edits_.count() >= kMaxEdits) {
    say("Too many of the server's files are open for editing already.");
    return false;
  }
  // Each file gets a folder of its own, so that two files of the same name do not meet.
  String folder(allocator()), number(allocator());
  edit.serial = ++edit_serial_;
  auto made = [&](StringView path) {
    const Status status = fs_->create_directory(path);
    return status == Status::Ok || status == Status::AlreadyExists;
  };
  if (!number_text(edit.serial, &number) || !TransferEngine::join_path(filesystem::layout::kFileTransferEdits, number.view(), &folder) ||
      !TransferEngine::join_path(folder.view(), entry->name.view(), &edit.local)) [[unlikely]] return false;
  if (!made(filesystem::layout::kAppStore) || !made(filesystem::layout::kFileTransferFolder) || !made(filesystem::layout::kFileTransferEdits) || !made(folder.view())) {
    say("\"%1\" cannot be opened: there is nowhere on this computer to put its copy.", entry->name.view());
    return false;
  }
  edit.size = entry->size;
  edit.item = engine_.add(TransferEngine::Direction::Download, edit.remote.view(), edit.local.view(), false, entry->size, static_cast<int32_t>(IfExists::Overwrite));
  if (!edit.item) {
    static_cast<void>(fs_->remove(folder.view()));
    say("The queue is full: \"%1\" was not opened.", entry->name.view());
    return false;
  }
  say("\"%1\" is being fetched to be opened.", entry->name.view());
  if (!edits_.push_back(util::move(edit))) [[unlikely]] return false;
  engine_.set_processing(true);
  return true;
}

// The downloads of files to edit that have ended: the copy is opened, or given up.
void TransferClient::edits_arrived() {
  TransferEngine::Item item(allocator());
  for (uint64_t i = edits_.count(); i-- > 0;) {
    Edit& edit = edits_[i];
    if (edit.item == 0) continue;
    const bool found = engine_.item(edit.item, &item);
    if (found && (item.state == ItemState::Queued || item.state == ItemState::Active || item.state == ItemState::Asking)) continue;
    const StringView name = last_component(edit.remote.view());
    if (!found || item.state != ItemState::Done) {
      say("\"%1\" could not be fetched, so it was not opened.", name);
      remove_edit(i);
      continue;
    }
    edit.item = 0;
    filesystem::DirectoryEntry now;
    if (fs_ && fs_->stat(edit.local.view(), &now) == Status::Ok) {
      edit.modified = now.modified;
      edit.size = now.size;
    }
    edit.opened = opener_ && opener_(opener_context_, edit.local.view());
    if (edit.opened) say("\"%1\" was opened. When you save it, File Transfer offers to upload it.", name);
    else say("\"%1\" was fetched, but nothing on this computer could open it.", name);
    if (!edit.opened) remove_edit(i);
  }
}

void TransferClient::ask_upload_edit() {
  if (!manager() || ask_.showing() || pending_ != Pending::None) return;
  bool waiting = false;
  for (const Edit& edit : edits_.view()) waiting |= edit.asked;
  if (!waiting) return;
  for (Edit& edit : edits_.view()) {
    if (!edit.asked) continue;
    String line(allocator());
    if (!format_message(&line, "\"%1\" was changed on this computer.", last_component(edit.remote.view()))) [[unlikely]] return;
    edit.asked = false;
    edit_asking_ = edit.serial;
    ask_.set_texts("File Transfer", line.view(), "Upload it to the server, in place of the file that is there?", "Upload", "Not Now");
    ask_.set_default_choice(MessageDialog::Choice::Decline);   // (it replaces the server's file: not what Enter does unasked)
    ask_.on_result({&call<&TransferClient::answered>, this});
    pending_ = Pending::UploadEdit;
    static_cast<void>(ask_.show(*manager()));
    return;
  }
}

// Now and then: how fast bytes move, and whether a file that is open for editing was saved.
void TransferClient::tick(uint64_t now_us) {
  if (!manager()) return;
  UiGuard lock(this);
  if (now_us - rate_us_ >= 1000000) {
    const uint64_t elapsed = now_us - rate_us_;
    bool changed = false;
    for (uint8_t way = 0; way < 2; ++way) {
      const uint64_t moved = engine_.bytes_moved(static_cast<TransferEngine::Direction>(way));
      const uint64_t rate = rate_us_ && moved >= rate_moved_[way] ? (moved - rate_moved_[way]) * 1000000 / elapsed : 0;
      changed |= rate != rate_[way];
      rate_[way] = rate;
      rate_moved_[way] = moved;
    }
    rate_us_ = now_us;
    if (changed) update_status();
  }
  if (edits_.count() == 0 || !fs_ || now_us - last_edit_check_us_ < 2000000) return;
  last_edit_check_us_ = now_us;
  bool ask = false;
  for (Edit& edit : edits_.view()) {
    filesystem::DirectoryEntry now;
    if (!edit.opened || fs_->stat(edit.local.view(), &now) != Status::Ok) continue;
    if (now.modified != edit.modified || now.size != edit.size) {
      edit.modified = now.modified;
      edit.size = now.size;
      edit.asked = true;
      if (!active()) say("\"%1\" was saved. Come back to File Transfer to upload it.", last_component(edit.remote.view()));
    }
    ask |= edit.asked;
  }
  // The question waits until this window is the one being worked in: saving in the editor does not take the keyboard away from it.
  if (ask && active()) ask_upload_edit();
}

// --- Transfers

bool TransferClient::queue_row(PaneId from, const filesystem::DirectoryEntry& entry) {
  const PaneId to = from == kLocal ? kRemote : kLocal;
  String source(allocator()), target(allocator());
  if (!item_path(from, entry.name.view(), &source) || !item_path(to, entry.name.view(), &target)) [[unlikely]] return false;
  const bool folder = entry.type == filesystem::NodeType::Directory;
  return engine_.add(from == kLocal ? TransferEngine::Direction::Upload : TransferEngine::Direction::Download, source.view(), target.view(), folder, folder ? 0 : entry.size) != 0;
}

uint32_t TransferClient::queue_selection(PaneId from, bool start) {
  Busy busy(this);
  UiGuard lock(this);
  if (session_ != Session::Connected || !usable(kLocal) || !usable(kRemote)) {
    say("Connect to a server to transfer files.");
    return 0;
  }
  const Pane& p = panes_[from];
  uint32_t added = 0, wanted = 0;
  for (uint32_t row = 0; row < p.list.item_count(); ++row) {
    const filesystem::DirectoryEntry* entry = p.list.is_selected(row) ? entry_at(from, static_cast<int32_t>(row)) : nullptr;
    if (!entry) continue;
    ++wanted;
    added += queue_row(from, *entry);
  }
  if (!wanted) {
    say(from == kLocal ? "Choose the files to upload on this computer's side first." : "Choose the files to download on the server's side first.");
    return 0;
  }
  String number(allocator());
  if (number_text(added, &number)) say(added == 1 ? "%1 item was added to the queue." : "%1 items were added to the queue.", number.view());
  if (added < wanted) say("The queue is full: not everything was added.");
  if (start && added) engine_.set_processing(true);
  return added;
}

void TransferClient::set_processing(bool on) {
  Busy busy(this);
  engine_.set_processing(on);
  update_commands();
}

bool TransferClient::stop_selected() {
  Busy busy(this);
  UiGuard lock(this);
  QueueList& queue = shown_queue();
  bool any = false;
  for (uint32_t row = 0; row < queue.list.item_count() && row < queue.ids.count(); ++row)
    if (queue.list.is_selected(row)) any |= engine_.cancel(queue.ids[row]);
  return any;
}

bool TransferClient::remove_selected() {
  Busy busy(this);
  UiGuard lock(this);
  QueueList& queue = shown_queue();
  bool any = false;
  for (uint32_t row = 0; row < queue.list.item_count() && row < queue.ids.count(); ++row)
    if (queue.list.is_selected(row)) {
      // (one that is under way is stopped first; it is then among the failed ones, from where it can be taken off or tried again)
      any |= engine_.remove(queue.ids[row]) || engine_.cancel(queue.ids[row]);
    }
  return any;
}

void TransferClient::stop_all() {
  Busy busy(this);
  engine_.cancel_all();
  engine_.set_processing(false);
}

void TransferClient::retry_failed() {
  Busy busy(this);
  if (engine_.retry(0)) engine_.set_processing(true);
}

void TransferClient::clear_finished() {
  Busy busy(this);
  engine_.clear_finished(true);
  engine_.clear_finished(false);
}

void TransferClient::set_if_exists(IfExists action) {
  engine_.set_if_exists(action);
  update_commands();
}

void TransferClient::toggle_preserve_times() {
  engine_.set_preserve_times(!engine_.preserve_times());
  update_commands();
}

void TransferClient::exists_answered() {
  Busy busy(this);
  UiGuard lock(this);
  if (exists_.accepted()) {
    static_cast<void>(engine_.answer(exists_.item_id(), exists_.action(), exists_.for_all()));
  } else {
    static_cast<void>(engine_.cancel(exists_.item_id()));
  }
  __atomic_store_n(&events_, true, __ATOMIC_SEQ_CST);   // (the next question, if there is one)
}

// --- What the engine reports

// From the engine's worker (or from whoever called the engine, where there are no threads).
void TransferClient::on_engine_changed(void* self) {
  auto* client = static_cast<TransferClient*>(self);
  __atomic_store_n(&client->events_, true, __ATOMIC_SEQ_CST);
  client->wake();
}

void TransferClient::wake() {
  if (!__atomic_load_n(&events_, __ATOMIC_SEQ_CST) || __atomic_load_n(&in_command_, __ATOMIC_SEQ_CST)) return;   // (whoever is in a command looks when it is done)
  if (__atomic_exchange_n(&dispatched_, true, __ATOMIC_SEQ_CST)) return;
  Window* win = window();
  if (!win) {   // (not on the screen: manager_changed() looks when it is)
    __atomic_store_n(&dispatched_, false, __ATOMIC_SEQ_CST);
    return;
  }
  win->dispatch({&TransferClient::on_events, this}, *this);
}

// What the engine reported while the window was not on the screen is shown when it is.
void TransferClient::manager_changed() {
  Frame::manager_changed();
  if (manager()) wake();
}

void TransferClient::command_done(const TransferEngine::Result& result) {
  const PaneId pane = result.tag < kPaneCount ? static_cast<PaneId>(result.tag) : kLocal;
  const StringView name = last_component(result.path.view());
  if (result.status != Status::Ok) {
    switch (result.kind) {
      case TransferEngine::CommandKind::MakeFolder: fail("The folder \"%1\" could not be made because %2.", name, result.status); break;
      case TransferEngine::CommandKind::Remove: fail("\"%1\" could not be deleted because %2.", name, result.status); break;
      case TransferEngine::CommandKind::Rename: fail("\"%1\" could not be renamed because %2.", name, result.status); break;
      case TransferEngine::CommandKind::SetMode: fail("The permissions of \"%1\" could not be changed because %2.", name, result.status); break;
      case TransferEngine::CommandKind::Call:
      case TransferEngine::CommandKind::List: break;
    }
    panes_[pane].rename_after = false;
  } else {
    switch (result.kind) {
      case TransferEngine::CommandKind::MakeFolder: say("The folder \"%1\" was made.", name); break;
      case TransferEngine::CommandKind::Remove: say("\"%1\" was deleted.", name); break;
      case TransferEngine::CommandKind::Rename: say("\"%1\" was renamed to \"%2\".", name, last_component(result.other.view())); break;
      case TransferEngine::CommandKind::SetMode: say("The permissions of \"%1\" were changed.", name); break;
      case TransferEngine::CommandKind::Call:
      case TransferEngine::CommandKind::List: break;
    }
  }
  panes_[pane].refresh_wanted = true;
}

void TransferClient::process_events() {
  UiGuard lock(this);
  if (processing_events_) return;   // (called from inside itself: the loop below looks again)
  processing_events_ = true;
  __atomic_add_fetch(&in_command_, 1, __ATOMIC_SEQ_CST);
  for (uint32_t round = 0; round < 16 && __atomic_exchange_n(&events_, false, __ATOMIC_SEQ_CST); ++round) {
    show_banners();
    while (UniquePointer<TransferEngine::Result> result = engine_.take_result()) {
      if (result->kind == TransferEngine::CommandKind::Call) {
        // Where the server puts the user: the folder a connection without one starts in.
        if (result->id != home_id_ || session_ != Session::Connecting) continue;
        home_id_ = 0;
        const bool known = result->status == Status::Ok && result->other.view().starts_with("/") && TransferSites::valid_folder(result->other.view());
        if (known || result->status == Status::Ok || result->status == Status::Unsupported || result->status == Status::NotFound) {
          if (!navigate(kRemote, known ? result->other.view() : StringView("/"))) drop_session(false);
        } else {
          connect_answered(*result);
        }
        continue;
      }
      if (result->kind != TransferEngine::CommandKind::List) {
        command_done(*result);
        continue;
      }
      const PaneId id = result->tag < kPaneCount ? static_cast<PaneId>(result->tag) : kLocal;
      Pane& pane = panes_[id];
      if (result->id != pane.list_id) continue;   // (another folder was asked for since)
      pane.list_id = 0;
      const bool connecting = id == kRemote && session_ == Session::Connecting;
      const bool mirrored = pane.mirrored;
      pane.mirrored = false;
      if (result->status == Status::Ok) {
        if (!pane.folder.assign(pane.wanted.view())) [[unlikely]] continue;
        pane.shown = util::move(result);
        if (connecting) {
          session_ = Session::Connected;
          __atomic_store_n(&expecting_prompt_, false, __ATOMIC_RELEASE);
          String server(allocator()), title(allocator());
          static_cast<void>(TransferSites::server_name(site_, &server));
          say("Connected to %1.", server.view());
          if (format_message(&title, "%1 - File Transfer", server.view())) set_title(title.view());
          save_known_hosts();
        }
        fill(id);
      } else if (connecting) {
        connect_answered(*result);
      } else {
        if (mirrored && sync_) sync_failed(id);
        else fail("The folder \"%1\" could not be shown because %2.", pane.wanted.view(), result->status);
        pane.path.set_text(pane.folder.view());
        pane.reselect.clear();
        pane.rename_after = false;
      }
    }
    for (uint8_t id = 0; id < kPaneCount; ++id)
      if (panes_[id].refresh_wanted) {
        panes_[id].refresh_wanted = false;
        refresh(static_cast<PaneId>(id));
      }
    refresh_queue();
    edits_arrived();
    show_prompts();
    // A file that is there already: one question at a time.
    TransferEngine::Item asking(allocator());
    if (!exists_.showing() && manager() && engine_.first_asking(&asking)) static_cast<void>(exists_.show(*manager(), asking, {&call<&TransferClient::exists_answered>, this}));
  }
  processing_events_ = false;
  update_commands();
  update_status();
  __atomic_store_n(&dispatched_, false, __ATOMIC_SEQ_CST);
  // (the worker may have reported between the last look and here, and left it to this command)
  if (__atomic_sub_fetch(&in_command_, 1, __ATOMIC_SEQ_CST) == 0) wake();
}

bool TransferClient::describe_item(const TransferEngine::Item& item, String* out) const {
  switch (item.state) {
    case ItemState::Queued: return out->assign("Waiting");
    case ItemState::Asking: return out->assign("The file is there already: waiting for your answer");
    case ItemState::Cancelled: return out->assign("Stopped");
    case ItemState::Done: return out->assign(item.skipped ? "Skipped" : "Transferred");
    case ItemState::Failed: return format_message(out, "Failed because %1", status_reason(item.status));
    case ItemState::Active: {
      if (item.folder) return out->assign("Reading the folder");
      String percent(allocator());
      const uint64_t done = item.done < item.size ? item.done : item.size;
      return number_text(item.size ? done * 100 / item.size : 0, &percent) && format_message(out, "Transferring, %1%", percent.view());
    }
  }
  return out->assign(StringView());
}

void TransferClient::fill_queue(QueueTab tab, uint32_t states) {
  QueueList& queue = queues_[tab];
  List<TransferEngine::Item> items(allocator());
  if (!engine_.items(&items, states, kMaxQueueRows)) [[unlikely]] return;
  bool same = items.count() == queue.ids.count() && items.count() == queue.list.item_count();
  for (uint64_t i = 0; same && i < items.count(); ++i) same = items[i].id == queue.ids[i];
  String status(allocator()), shown(allocator());
  if (same) {
    // The same transfers as before: only what is said about them may have changed (and what is chosen stays chosen).
    for (uint64_t i = 0; i < items.count(); ++i) {
      const uint32_t row = static_cast<uint32_t>(i);
      if (!describe_item(items[i], &status) || !queue.list.item_text(row, kQueueStatusColumn, &shown)) [[unlikely]] continue;
      if (!shown.view().equals(status.view())) queue.list.set_item_text(row, kQueueStatusColumn, status.view());
    }
    return;
  }
  const int32_t selected = queue.list.selected_item();
  const uint32_t chosen = selected >= 0 && static_cast<uint64_t>(selected) < queue.ids.count() ? queue.ids[static_cast<uint64_t>(selected)] : 0;
  queue.list.clear_items();
  while (queue.ids.count()) queue.ids.remove_at(queue.ids.count() - 1);
  String source(allocator()), target(allocator()), size(allocator());
  int32_t choose = -1;
  for (const TransferEngine::Item& item : items.view()) {
    size.clear();
    if (!item.folder) static_cast<void>(format_size(item.size, &size));
    if (!display_path(item.source.view(), &source) || !display_path(item.target.view(), &target) || !describe_item(item, &status)) [[unlikely]] break;
    const StringView cells[] = {source.view(), item.direction == TransferEngine::Direction::Upload ? StringView("Upload") : StringView("Download"), target.view(), size.view(),
                                status.view()};
    const int32_t row = queue.list.add_item(cells, 5, item.folder ? ItemIcon::Folder : ItemIcon::File);
    if (row < 0 || !queue.ids.push_back(item.id)) [[unlikely]] break;
    if (item.id == chosen) choose = row;
  }
  if (choose >= 0) queue.list.select_item(choose);
}

void TransferClient::refresh_queue() {
  const uint64_t version = engine_.version();
  if (version != seen_version_) {
    seen_version_ = version;
    fill_queue(kQueued, TransferEngine::state_bit(ItemState::Queued) | TransferEngine::state_bit(ItemState::Active) | TransferEngine::state_bit(ItemState::Asking));
    fill_queue(kFailed, TransferEngine::state_bit(ItemState::Failed) | TransferEngine::state_bit(ItemState::Cancelled));
    fill_queue(kSuccessful, TransferEngine::state_bit(ItemState::Done));
  }
  // The queue has run empty after something was transferred or failed: what arrived is in the folders now.
  const TransferEngine::Totals totals = engine_.totals();
  const uint32_t finished = totals.done + totals.failed;
  if (finished > seen_finished_ && !totals.waiting()) {
    String failed(allocator());
    if (totals.failed && number_text(totals.failed, &failed)) say(totals.failed == 1 ? "The queue is finished. %1 transfer failed." : "The queue is finished. %1 transfers failed.", failed.view());
    else say("The queue is finished.");
    refresh(kLocal);
    refresh(kRemote);
  }
  if (!totals.waiting() || finished < seen_finished_) seen_finished_ = finished;
}

// --- What the menus and the status bar show

void TransferClient::update_commands() {
  UiGuard lock(this);
  const bool connected = session_ == Session::Connected;
  const PaneId pane = active_pane();
  const bool can = usable(pane);
  const uint32_t chosen = can ? selected_count(pane) : 0;
  const TransferEngine::Totals totals = engine_.totals();
  QueueList& queue = shown_queue();
  const bool queue_chosen = queue.list.selection_count() > 0;
  auto set = [](MenuItem* item, bool enabled) {
    if (item && item->enabled() != enabled) item->set_enabled(enabled);
  };
  auto check = [](MenuItem* item, bool checked) {
    if (item && item->checked() != checked) item->set_checked(checked);
  };
  set(disconnect_item_, session_ != Session::Disconnected);
  set(reconnect_item_, !site_.host.empty() && fs_ && access_);
  set(new_folder_item_, can);
  set(rename_item_, can && chosen == 1 && panes_[pane].list.selection_count() == 1);
  set(delete_item_, chosen > 0);
  const filesystem::DirectoryEntry* one = pane == kRemote && chosen == 1 && panes_[pane].list.selection_count() == 1 ? entry_at(pane, panes_[pane].list.selected_item()) : nullptr;
  set(edit_item_, connected && one && one->type != filesystem::NodeType::Directory);
  set(permissions_item_, connected && pane == kRemote && chosen > 0);
  set(properties_item_, chosen == 1 && panes_[pane].list.selection_count() == 1);
  check(sync_item_, sync_);
  set(sync_item_, connected || sync_);
  check(compare_item_, compare_);
  set(select_all_item_, panes_[pane].list.item_count() > 0);
  set(up_item_, can && panes_[pane].folder.size() > 1);
  check(log_item_, log_shown_);
  check(queue_item_, queue_shown_);
  set(upload_item_, connected && selected_count(kLocal) > 0);
  set(download_item_, connected && selected_count(kRemote) > 0);
  set(add_item_, connected && chosen > 0);
  for (uint32_t i = 0; i < TransferEngine::kIfExistsCount; ++i) check(if_exists_items_[i], static_cast<uint32_t>(engine_.if_exists()) == i);
  check(times_item_, engine_.preserve_times());
  check(process_item_, engine_.processing());
  set(process_item_, engine_.processing() || totals.waiting() > 0);
  set(stop_item_, queue_chosen && &queue == &queues_[kQueued]);
  set(stop_all_item_, totals.waiting() > 0);
  set(retry_item_, totals.failed + totals.cancelled > 0);
  set(remove_item_, queue_chosen);
  set(clear_item_, totals.done + totals.failed + totals.cancelled > 0);
  if (disconnect_.enabled() != (session_ != Session::Disconnected)) disconnect_.set_enabled(session_ != Session::Disconnected);
}

void TransferClient::update_pane_menu(PaneId id) {
  UiGuard lock(this);
  last_active_ = id;
  Pane& pane = panes_[id];
  const bool can = usable(id), connected = session_ == Session::Connected;
  const uint32_t chosen = can ? selected_count(id) : 0;
  pane.menu_transfer->set_enabled(connected && chosen > 0);
  pane.menu_queue->set_enabled(connected && chosen > 0);
  pane.menu_new_folder->set_enabled(can);
  pane.menu_rename->set_enabled(chosen == 1 && pane.list.selection_count() == 1);
  pane.menu_delete->set_enabled(chosen > 0);
  pane.menu_refresh->set_enabled(can);
  if (pane.menu_permissions) pane.menu_permissions->set_enabled(connected && chosen > 0);
  pane.menu_properties->set_enabled(chosen == 1 && pane.list.selection_count() == 1);
  if (pane.menu_edit) {
    const filesystem::DirectoryEntry* one = chosen == 1 && pane.list.selection_count() == 1 ? entry_at(id, pane.list.selected_item()) : nullptr;
    pane.menu_edit->set_enabled(connected && one && one->type != filesystem::NodeType::Directory);
  }
}

void TransferClient::update_queue_menu() {
  update_commands();
  queue_menu_stop_->set_enabled(stop_item_ && stop_item_->enabled());
  queue_menu_remove_->set_enabled(remove_item_ && remove_item_->enabled());
  queue_menu_retry_->set_enabled(retry_item_ && retry_item_->enabled());
  queue_menu_clear_->set_enabled(clear_item_ && clear_item_->enabled());
}

void TransferClient::update_status() {
  UiGuard lock(this);
  const TransferEngine::Totals totals = engine_.totals();
  String text(allocator()), server(allocator()), waiting(allocator()), failed(allocator());
  static_cast<void>(TransferSites::server_name(site_, &server));
  switch (session_) {
    case Session::Disconnected: static_cast<void>(text.assign("Not connected.")); break;
    case Session::Connecting: static_cast<void>(format_message(&text, "Connecting to %1...", server.view())); break;
    case Session::Connected: static_cast<void>(format_message(&text, "Connected to %1.", server.view())); break;
  }
  if (totals.waiting() + totals.failed && number_text(totals.waiting(), &waiting) && number_text(totals.failed, &failed)) {
    String queue(allocator());
    if (format_message(&queue, engine_.processing() ? "  Transferring: %1 waiting, %2 failed." : "  Queue: %1 waiting, %2 failed.", waiting.view(), failed.view()))
      static_cast<void>(text.append(queue.view()));
  }
  const bool running = engine_.processing() && totals.waiting() > 0;
  if (running) {
    // How fast, each way that is moving.
    static constexpr StringView kWays[2] = {"  Downloading at %1 a second.", "  Uploading at %1 a second."};
    for (uint8_t way = 0; way < 2; ++way) {
      String rate(allocator()), part(allocator());
      if (rate_[way] && format_size(rate_[way], &rate) && format_message(&part, kWays[way], rate.view())) static_cast<void>(text.append(part.view()));
    }
  }
  if (!status_.text().equals(text.view())) status_.set_text(text.view());
  if (running) {
    progress_.set_maximum(totals.bytes_total ? totals.bytes_total : 1);
    progress_.set_value(totals.bytes_done);
  }
  if (progress_.visible() != running) {
    progress_.set_visible(running);
    status_bar_.layout();
  }
}

void TransferClient::toggle_log() {
  UiGuard lock(this);
  log_shown_ = !log_shown_;
  log_.set_visible(log_shown_);
  layout();
  update_commands();
}

void TransferClient::toggle_queue() {
  UiGuard lock(this);
  queue_shown_ = !queue_shown_;
  bottom_.set_visible(queue_shown_);
  layout();
  update_commands();
}

// --- Keys, dragging, closing

bool TransferClient::on_key(const KeyArgs& args) {
  namespace key = hardware::key;
  const bool in_list = panes_[kLocal].list.focused() || panes_[kRemote].list.focused();
  const bool renaming = panes_[kLocal].list.renaming() || panes_[kRemote].list.renaming();
  if (args.usage == key::kEnter || args.usage == key::kKeypadEnter) {
    for (uint8_t id = 0; id < kPaneCount; ++id)
      if (panes_[id].path.focused()) {
        path_entered(static_cast<PaneId>(id));
        return true;
      }
    if (host_.focused() || user_.focused() || password_box_.focused() || port_.focused()) {
      static_cast<void>(connect_quick());
      return true;
    }
  }
  if (args.usage == kKeyF5) {
    refresh(active_pane());
    return true;
  }
  if (in_list && !renaming) {
    if (args.usage == kKeyF2) return rename_selected() || true;
    if (args.usage == key::kDelete) return ask_delete() || true;
    if (args.usage == key::kEnter && (args.modifiers & (hardware::modifier::kLeftAlt | hardware::modifier::kRightAlt))) return show_properties() || true;
    if (args.usage == key::kBackspace) return go_up(active_pane()) || true;
    if ((args.modifiers & hardware::modifier::kControl) && args.usage == key::kA) return select_all() || true;
  }
  return Frame::on_key(args);
}

void TransferClient::layout() {
  // The two sides share the width.
  const int32_t width = static_cast<int32_t>(client_rect().width);
  if (width > 0) panes_[kLocal].panel.set_size(width / 2, 0);
  Frame::layout();
}

bool TransferClient::drag_text(PaneId pane, int32_t item, String* text) {
  const filesystem::DirectoryEntry* entry = entry_at(pane, item);
  if (!entry || session_ != Session::Connected) return false;
  last_active_ = pane;
  return item_path(pane, entry->name.view(), text);
}

// The side a point of the window is over (-1: neither).
int32_t TransferClient::pane_at(int32_t x, int32_t y) const {
  const Point mine = window_origin();
  for (uint8_t id = 0; id < kPaneCount; ++id) {
    const Point origin = panes_[id].panel.window_origin();
    const Rect2D bounds = panes_[id].panel.bounds();
    const Rect2D area = {origin.x - mine.x, origin.y - mine.y, bounds.width, bounds.height};
    if (contains(area, x, y)) return id;
  }
  return -1;
}

// What is dragged from one side is transferred when it is dropped on the other.
bool TransferClient::accepts_drop(StringView text, int32_t x, int32_t y, const Control* source) const {
  if (session_ != Session::Connected || text.empty()) return false;
  const int32_t over = pane_at(x, y);
  return (source == &panes_[kLocal].list && over == kRemote) || (source == &panes_[kRemote].list && over == kLocal);
}

void TransferClient::on_drop(StringView text, int32_t x, int32_t y, const Control* source) {
  if (!accepts_drop(text, x, y, source)) return;
  static_cast<void>(queue_selection(source == &panes_[kLocal].list ? kLocal : kRemote, true));
}

bool TransferClient::close_requested() {
  UiGuard lock(this);
  const bool running = engine_.processing() && engine_.totals().waiting() > 0;
  if (running && !close_confirmed_ && manager()) {
    if (ask_.showing()) return false;
    ask_.set_texts("File Transfer", "Transfers are still under way.", "Closing the window stops them. Files that were not finished stay as far as they got.", "Stop and Close",
                   "Cancel");
    ask_.set_default_choice(MessageDialog::Choice::Decline);
    ask_.on_result({&call<&TransferClient::answered>, this});
    pending_ = Pending::Close;
    static_cast<void>(ask_.show(*manager()));
    return false;
  }
  close_confirmed_ = false;
  engine_.set_processing(false);
  drop_session(false);
  return true;
}

}  // namespace desktop
