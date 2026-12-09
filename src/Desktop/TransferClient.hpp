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

// File Transfer: copies files between this computer and a server, over SFTP (SSH), FTP over TLS (explicit or implicit) or plain FTP. See
// docs/FileTransfer.md.
//
// The window has this computer's files on the left and the server's on the right, a queue of transfers below them and a log of what
// happened above. A server is reached from the row under the menu (host, user name, password, port, protocol - or a whole address such
// as sftp://user@host/folder in the host box) or from the Site Manager, which keeps servers by name (TransferSites; never a password).
//
// Nothing here talks to the network on the interface thread: the lists of both sides, new folders, renames, deletions and the transfers
// all go through a TransferEngine, whose worker thread tells the window when something changed (process_events()).
//
// The servers themselves are the network file systems mounted at /SFTP and /FTPS (network::SftpFileSystem, network::FtpFileSystem); the
// window reaches their settings through ITransferAccess, which main.cpp implements over them.
#pragma once
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Desktop/CredentialsDialog.hpp"
#include "Desktop/SiteManager.hpp"
#include "Desktop/TransferDialogs.hpp"
#include "Desktop/TransferEngine.hpp"
#include "Desktop/TransferSites.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/ContextMenu.hpp"
#include "Gui/Controls/DropDown.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/ListView.hpp"
#include "Gui/Controls/Menu.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/ProgressBar.hpp"
#include "Gui/Controls/TabControl.hpp"
#include "Gui/Controls/TextBox.hpp"
#include "Gui/MessageDialog.hpp"
#include "Gui/NoticeDialog.hpp"
#include "Gui/Windows/Frame.hpp"

namespace desktop {

// What the window needs of the network file systems behind /SFTP and /FTPS.
// One thing a server wants to know when somebody signs in (SSH "keyboard-interactive": a password, a one-time code, ...).
struct TransferPrompt {
  explicit TransferPrompt(allocators::IAllocator& allocator) : text(allocator) {}
  String text;
  bool echo = false;   // what is typed may be shown
};

// Who answers the server's questions. Called on the thread that makes the connection (a worker of the transfer engine), not the interface's.
class ITransferPrompter {
 public:
  // The answers to `prompts`, one each, in order. False: nobody answered (the sign-in then fails with LoginRequired).
  virtual bool answer(StringView name, StringView instruction, const List<TransferPrompt>& prompts, List<String>* answers) = 0;
  // Text the server wants shown before anybody signs in.
  virtual void banner(StringView text) = 0;

 protected:
  ~ITransferPrompter() = default;
};

// What a connection is made with.
struct TransferLogin {
  StringView user, password;
  bool has_login = false;        // `user` signs in (with `password`, the key, or by answering the server's questions)
  ConstByteView key_file;        // SiteLogon::KeyFile: what the private key's file holds
  StringView passphrase;         // and what opens it, if it is encrypted
  StringView proxy_password;
  ConstByteView certificate;     // the key's certificate (what "<key file>-cert.pub" holds), if it has one
  bool use_agent = false;        // SiteLogon::Agent: the keys of the key agent sign in
  // FTP active mode: the address the server is told to connect to (empty: found automatically, through the router where there is one),
  // and the ports listened on (0: any).
  StringView active_address;
  uint16_t active_first_port = 0, active_last_port = 0;
  uint32_t connections = 1;      // how many connections to the server there may be at once
  ITransferPrompter* prompter = nullptr;
};

// The way to the network file systems' settings: what the window cannot say through paths. main.cpp implements it over SftpFileSystem and
// FtpFileSystem; tests give their own.
class ITransferAccess {
 public:
  // Before a connection: drops the connections there are to the site's server and says how the next ones are made and who signs in.
  // Ok, or why the key file cannot be used: LoginRequired (it is encrypted and the passphrase is missing), LoginFailed (the passphrase is
  // wrong), Corrupt, Unsupported.
  virtual filesystem::Status sign_in(const Site& site, const TransferLogin& login) = 0;
  // Drops the connections and forgets the login.
  virtual void sign_out(const Site& site) = 0;
  // The name the server's identity is kept under in trust(). False if the site has none (plain FTP) or memory ran out.
  virtual bool trust_key(const Site& site, String* key) = 0;
  // The identities accepted so far (nullptr: none are kept, and every server is taken as it comes).
  virtual network::HostTrust* trust() = 0;
  // The folder the server puts the user in ("/home/ann"). Connects if need be, so it waits for the network: not for the interface's thread.
  virtual filesystem::Status home_folder(const Site& site, String* out) = 0;
  // --- The system's key agent
  virtual bool agent_available() = 0;
  // The keys it holds. False if memory ran out.
  virtual bool agent_keys(List<TransferAgentKey>* out) = 0;
  // Opens the private key a file holds and gives it to the agent under `name`. Ok; AlreadyExists (it holds that key); or why the file
  // cannot be used, as sign_in() says it.
  virtual filesystem::Status agent_add(ConstByteView key_file, StringView passphrase, ConstByteView certificate, StringView name) = 0;
  virtual bool agent_remove(StringView fingerprint) = 0;
  virtual void agent_remove_all() = 0;

 protected:
  ~ITransferAccess() = default;
};

class TransferClient : public gui::Frame, private ITransferPrompter {
 public:
  enum class Session : uint8_t { Disconnected, Connecting, Connected };
  enum PaneId : uint8_t { kLocal, kRemote, kPaneCount };
  enum QueueTab : uint8_t { kQueued, kFailed, kSuccessful, kQueueTabCount };
  static constexpr uint32_t kMaxQueueRows = 500, kMaxLogLines = 1000;

  explicit TransferClient(allocators::IAllocator& allocator);
  ~TransferClient();

  // The file system both sides are in (nullptr: none), the saved sites, and the way to the servers' settings. All must outlive the window.
  void set_file_system(filesystem::IFileSystem* fs);
  void set_sites(TransferSites* sites);
  // Opens a file with the program that shows its kind (for Edit on a server's file). Without one, Edit only downloads.
  using OpenFunction = bool (*)(void* context, StringView path);
  void set_opener(OpenFunction function, void* context) { opener_ = function; opener_context_ = context; }
  // Called now and then with the time (microseconds): looks whether a file that is being edited was saved.
  void tick(uint64_t now_us);
  void set_access(ITransferAccess* access) { access_ = access; }
  void set_notices(gui::NoticeDialog* notices) { notices_ = notices; site_manager_.set_notices(notices); }
  void set_clock(const uint64_t* now_us);

  // --- The connection
  // Connects to the site (and leaves the server it was connected to). False, with the reason in the log, if the site is not valid.
  bool connect(const Site& site, StringView password);
  // What the Connect button does: connects to what the row under the menu says.
  bool connect_quick();
  void disconnect();
  bool reconnect();
  Session session() const { return session_; }
  const Site& site() const { return site_; }

  // --- The two sides
  // Shows another folder of a side ("/Desktop/Documents" here, "/home/user" on the server).
  bool navigate(PaneId pane, StringView folder);
  bool go_up(PaneId pane);
  void refresh(PaneId pane);
  StringView folder(PaneId pane) const { return panes_[pane].folder.view(); }
  PaneId active_pane() const;
  // Of the active side: a new folder (whose name can then be typed), renaming the chosen item in place, deleting the chosen items (asks first).
  bool new_folder();
  bool rename_selected();
  bool ask_delete();
  bool select_all();

  // --- Transfers
  // Puts what is chosen on a side in the queue, to go to the folder shown on the other side; `start` also starts the queue.
  uint32_t queue_selection(PaneId from, bool start);
  uint32_t upload() { return queue_selection(kLocal, true); }
  uint32_t download() { return queue_selection(kRemote, true); }
  uint32_t add_to_queue() { return queue_selection(active_pane(), false); }
  void set_processing(bool on);
  void toggle_processing() { set_processing(!engine_.processing()); }
  // Of the queue list shown: stops, or takes off the list, what is chosen in it.
  bool stop_selected();
  bool remove_selected();
  void stop_all();
  void retry_failed();
  void clear_finished();
  void set_if_exists(TransferEngine::IfExists action);
  void toggle_preserve_times();

  // Carries out what the engine reported since the last call: lists, results of commands, the queue's progress, questions. (Runs by itself
  // when the engine says something changed; public for tests that drive the engine by hand.)
  void process_events();

  void show_site_manager();
  // --- Settings and passwords
  // How many files move at once and how fast, from the saved settings and the site connected to.
  void apply_settings();
  void show_settings();
  // Chooses or changes the master password that saved passwords are kept under.
  void show_master_password();
  // The keys of the key agent: shown, added from files, removed.
  void show_key_agent();
  // Adds the private key in `path` (a file of this computer) to the key agent; asks for its passphrase when it has one.
  bool add_agent_key(StringView path);
  // --- More to do with what is chosen on the server
  bool ask_permissions();
  // What is known about the one item that is chosen. This computer's: the handler of on_properties() shows it (properties_path() is its
  // path); without one, and for the server's, a notice says what the list knows (asking the server again would wait for the network).
  bool show_properties();
  void on_properties(gui::Handler handler) { properties_ = handler; }
  StringView properties_path() const { return properties_path_.view(); }
  // Downloads the chosen file of the server, opens it, and offers to upload it again whenever it has been saved.
  bool edit_selected();
  uint32_t edit_count() const { return static_cast<uint32_t>(edits_.count()); }
  // --- Two ways of looking at both sides together
  // A step into a folder, or up, on one side is taken on the other side too.
  void toggle_sync();
  bool synchronized() const { return sync_; }
  // Each side says what the other has differently: only here, newer, older, of another size.
  void toggle_compare();
  bool comparing() const { return compare_; }
  static constexpr uint32_t kCompareSlackSeconds = 60;   // times this close count as the same (servers and disks round them differently)
  // "rwxr-xr-x": permission bits as ls shows them. False if memory ran out.
  static bool format_mode(uint16_t mode, String* out);
  void toggle_log();
  void toggle_queue();
  void about();

  TransferEngine& engine() { return engine_; }
  gui::MenuBar& menu_bar() { return menu_; }
  gui::TextBox& host_box() { return host_; }
  gui::TextBox& user_box() { return user_; }
  gui::TextBox& password_box() { return password_box_; }
  gui::TextBox& port_box() { return port_; }
  gui::DropDown& protocol_box() { return protocol_; }
  gui::Button& connect_button() { return connect_; }
  gui::Button& disconnect_button() { return disconnect_; }
  gui::ListView& log_list() { return log_; }
  gui::ListView& list(PaneId pane) { return panes_[pane].list; }
  gui::TextBox& path_box(PaneId pane) { return panes_[pane].path; }
  gui::ContextMenu& pane_menu(PaneId pane) { return panes_[pane].menu; }
  gui::TabControl& queue_tabs() { return tabs_; }
  gui::ListView& queue_list(QueueTab tab) { return queues_[tab].list; }
  gui::ContextMenu& queue_menu() { return queue_menu_; }
  gui::ProgressBar& progress_bar() { return progress_; }
  StringView status() const { return status_.text(); }
  gui::MessageDialog& question() { return ask_; }
  CredentialsDialog& credentials_dialog() { return credentials_; }
  ServerIdentityDialog& identity_dialog() { return identity_; }
  FileExistsDialog& exists_dialog() { return exists_; }
  SiteManager& site_manager() { return site_manager_; }
  FormDialog& form() { return form_; }
  KeyAgentDialog& key_agent_dialog() { return agent_dialog_; }
  FileDialog& agent_file_dialog() { return agent_files_; }
  PermissionsDialog& permissions_dialog() { return permissions_; }
  static constexpr uint32_t kCompareColumnLocal = 4, kCompareColumnRemote = 5, kPermissionsColumn = 4;

  bool on_key(const gui::KeyArgs& args) override;
  void layout() override;
  bool accepts_drop(StringView text, int32_t x, int32_t y, const gui::Control* source) const override;
  void on_drop(StringView text, int32_t x, int32_t y, const gui::Control* source) override;

 protected:
  bool close_requested() override;
  void manager_changed() override;

 private:
  struct Pane {
    explicit Pane(allocators::IAllocator& allocator)
        : panel(allocator), header(allocator), title(allocator), path(allocator), list(allocator), menu(allocator), folder(allocator), wanted(allocator), reselect(allocator) {}
    gui::Panel panel, header;
    gui::Label title;
    gui::TextBox path;
    gui::ListView list;
    gui::ContextMenu menu;
    gui::MenuItem* menu_transfer = nullptr;
    gui::MenuItem* menu_queue = nullptr;
    gui::MenuItem* menu_rename = nullptr;
    gui::MenuItem* menu_delete = nullptr;
    gui::MenuItem* menu_new_folder = nullptr;
    gui::MenuItem* menu_refresh = nullptr;
    gui::MenuItem* menu_permissions = nullptr;
    gui::MenuItem* menu_edit = nullptr;
    gui::MenuItem* menu_properties = nullptr;
    String folder;                               // the folder shown, as the side names it
    String wanted;                               // the folder asked for (list_id)
    String reselect;                             // the name to choose once the folder has been read again
    UniquePointer<TransferEngine::Result> shown; // what is in the list
    uint32_t list_id = 0;                        // the engine's number of the list being read (0: none)
    bool rename_after = false;                   // start renaming `reselect` when it is there (a new folder)
    bool refresh_wanted = false;
    bool has_parent = false;                     // the first row is ".."
    bool mirrored = false;                       // the folder being read was asked for by synchronized browsing
  };
  struct QueueList {
    explicit QueueList(allocators::IAllocator& allocator) : list(allocator), ids(allocator) {}
    gui::ListView list;
    List<uint32_t> ids;                          // the items in the rows
  };
  enum class Pending : uint8_t { None, Delete, PlainFtp, Close, ResetVault, UploadEdit, AgentRemoveAll };
  // What form_ was opened for.
  enum Purpose : uint32_t { kUnlockForConnect, kUnlockForSites, kMasterCreate, kMasterCreateForSites, kMasterChange, kPassphrase, kPrompts, kSettings, kAgentPassphrase };
  // What a side says about an item when the two are compared.
  enum Mark : uint8_t { kSame, kOnlyHere, kNewer, kOlder, kOtherSize };
  struct Edit {
    explicit Edit(allocators::IAllocator& allocator) : local(allocator), remote(allocator) {}
    String local, remote;          // the copy on this computer, and the server's file (full paths)
    uint32_t serial = 0;
    uint32_t item = 0;             // the download that fetches it (0 once it has arrived)
    uint64_t modified = 0, size = 0;   // of the copy when it was last looked at
    bool opened = false, asked = false;
  };
  struct Stashed {
    explicit Stashed(allocators::IAllocator& allocator) : text(allocator) {}
    uint32_t round = 0;
    String text;
  };
  enum class PromptState : uint8_t { None, Waiting, Answered, Cancelled };

  template <auto Method>
  static void call(void* self, gui::Control&) { (static_cast<TransferClient*>(self)->*Method)(); }
  template <uint32_t Index>
  static void on_if_exists(void* self, gui::Control&);
  template <uint8_t Id>
  static void on_activated(void* self, gui::Control&) { static_cast<TransferClient*>(self)->activated(static_cast<PaneId>(Id)); }
  template <uint8_t Id>
  static void on_renamed(void* self, gui::Control&) { static_cast<TransferClient*>(self)->renamed(static_cast<PaneId>(Id)); }
  template <uint8_t Id>
  static void on_pane_menu(void* self, gui::Control&) { static_cast<TransferClient*>(self)->update_pane_menu(static_cast<PaneId>(Id)); }
  template <uint8_t Id>
  static void on_pane_picked(void* self, gui::Control&);
  template <uint8_t Id>
  static bool on_drag(void* self, int32_t item, String* text) { return static_cast<TransferClient*>(self)->drag_text(static_cast<PaneId>(Id), item, text); }
  static void on_engine_changed(void* self);
  void wake();   // has process_events() run on the interface's thread, if there is something to look at and nobody is looking
  static void on_events(void* self, gui::Control&) { static_cast<TransferClient*>(self)->process_events(); }

  void build_menus();
  void build_pane(PaneId id, StringView title);
  void update_commands();
  void update_pane_menu(PaneId id);
  void update_queue_menu();
  void update_status();
  void say(StringView text);                                   // a line in the log
  void say(StringView pattern, StringView first, StringView second = StringView());
  void fail(StringView pattern, StringView name, filesystem::Status status);   // a line in the log and a notice
  void notify(gui::NoticeKind kind, StringView text, StringView about = StringView());
  bool full_path(PaneId pane, StringView folder, String* out) const;
  bool item_path(PaneId pane, StringView name, String* out) const;
  const filesystem::DirectoryEntry* entry_at(PaneId pane, int32_t row) const;
  void fill(PaneId pane);
  void clear_pane(PaneId pane);
  void activated(PaneId pane);
  void renamed(PaneId pane);
  bool drag_text(PaneId pane, int32_t item, String* text);
  bool queue_row(PaneId from, const filesystem::DirectoryEntry& entry);
  void path_entered(PaneId pane);
  void begin_connect();
  void start_waiting();
  void drop_session(bool say_so);
  uint32_t selected_count(PaneId pane) const;
  bool usable(PaneId pane) const { return fs_ && (pane == kLocal || session_ == Session::Connected) && panes_[pane].shown; }
  int32_t pane_at(int32_t x, int32_t y) const;
  void connect_answered(const TransferEngine::Result& result);
  void ask_identity();
  void ask_login(bool refused);
  void identity_answered();
  void login_answered();
  void exists_answered();
  void sites_closed();
  void answered();
  void delete_now();
  void command_done(const TransferEngine::Result& result);
  void refresh_queue();
  void fill_queue(QueueTab tab, uint32_t states);
  bool describe_item(const TransferEngine::Item& item, String* out) const;
  bool display_path(StringView path, String* out) const;
  QueueList& shown_queue() { return queues_[tabs_.selected_page() >= 0 && tabs_.selected_page() < kQueueTabCount ? tabs_.selected_page() : 0]; }
  void save_known_hosts();
  // ITransferPrompter (on a worker of the engine)
  bool answer(StringView name, StringView instruction, const List<TransferPrompt>& prompts, List<String>* answers) override;
  void banner(StringView text) override;
  static filesystem::Status home_call(void* self, StringView path, String* other);
  bool load_key();
  filesystem::Status read_small_file(StringView path, ByteBuffer* out);
  void refresh_agent_keys();
  void agent_add_now();
  void agent_file_picked();
  void agent_remove_now();
  void agent_remove_all_now();
  void agent_closed();
  void try_agent_key(bool asked);
  void ask_unlock(Purpose purpose);
  void ask_passphrase(bool wrong);
  void show_prompts();
  void form_check();
  void form_answered();
  void sites_need_vault();
  void ask_reset_vault();
  void permissions_answered();
  uint32_t connection_limit() const;
  void show_banners();
  void cancel_prompt();
  void mirror_step(PaneId from, StringView name);   // (empty name: up)
  void sync_failed(PaneId pane);
  void apply_compare();
  void set_compare_columns();
  void edits_arrived();
  void ask_upload_edit();
  void remove_edits();
  void permissions_now() { static_cast<void>(ask_permissions()); }
  void edit_now() { static_cast<void>(edit_selected()); }
  void properties_now() { static_cast<void>(show_properties()); }
  void forget_login();
  void remove_edit(uint64_t index);
  void refresh_now() { refresh(active_pane()); }
  void up_now() { static_cast<void>(go_up(active_pane())); }
  void close_now() { close(); }
  void new_folder_now() { static_cast<void>(new_folder()); }
  void rename_now() { static_cast<void>(rename_selected()); }
  void delete_ask_now() { static_cast<void>(ask_delete()); }
  void select_all_now() { static_cast<void>(select_all()); }
  void upload_now() { static_cast<void>(upload()); }
  void download_now() { static_cast<void>(download()); }
  void queue_now() { static_cast<void>(add_to_queue()); }
  void stop_selected_now() { static_cast<void>(stop_selected()); }
  void remove_selected_now() { static_cast<void>(remove_selected()); }
  void connect_now() { static_cast<void>(connect_quick()); }
  void reconnect_now() { static_cast<void>(reconnect()); }
  void transfer_active() { static_cast<void>(queue_selection(active_pane(), true)); }

  // (the engine is declared before everything that shows it and is destroyed after it; its worker is stopped first, in the destructor)
  TransferEngine engine_;
  gui::MenuBar menu_;
  gui::Panel connect_row_, status_bar_, sides_, bottom_;
  gui::Label host_label_, user_label_, password_label_, port_label_, protocol_label_, status_;
  gui::TextBox host_, user_, password_box_, port_;
  gui::DropDown protocol_;
  gui::Button connect_, disconnect_;
  gui::ListView log_;
  Pane panes_[kPaneCount];
  gui::TabControl tabs_;
  QueueList queues_[kQueueTabCount];
  gui::ContextMenu queue_menu_;
  gui::ProgressBar progress_;
  gui::MessageDialog ask_;
  CredentialsDialog credentials_;
  ServerIdentityDialog identity_;
  FileExistsDialog exists_;
  SiteManager site_manager_;
  FormDialog form_;
  PermissionsDialog permissions_;
  KeyAgentDialog agent_dialog_;
  FileDialog agent_files_;

  gui::MenuItem* disconnect_item_ = nullptr;
  gui::MenuItem* reconnect_item_ = nullptr;
  gui::MenuItem* new_folder_item_ = nullptr;
  gui::MenuItem* rename_item_ = nullptr;
  gui::MenuItem* delete_item_ = nullptr;
  gui::MenuItem* select_all_item_ = nullptr;
  gui::MenuItem* up_item_ = nullptr;
  gui::MenuItem* log_item_ = nullptr;
  gui::MenuItem* queue_item_ = nullptr;
  gui::MenuItem* upload_item_ = nullptr;
  gui::MenuItem* download_item_ = nullptr;
  gui::MenuItem* add_item_ = nullptr;
  gui::MenuItem* if_exists_items_[TransferEngine::kIfExistsCount] = {};
  gui::MenuItem* times_item_ = nullptr;
  gui::MenuItem* process_item_ = nullptr;
  gui::MenuItem* stop_item_ = nullptr;
  gui::MenuItem* stop_all_item_ = nullptr;
  gui::MenuItem* retry_item_ = nullptr;
  gui::MenuItem* remove_item_ = nullptr;
  gui::MenuItem* clear_item_ = nullptr;
  gui::MenuItem* queue_menu_stop_ = nullptr;
  gui::MenuItem* queue_menu_remove_ = nullptr;
  gui::MenuItem* queue_menu_retry_ = nullptr;
  gui::MenuItem* queue_menu_clear_ = nullptr;
  gui::MenuItem* permissions_item_ = nullptr;
  gui::MenuItem* edit_item_ = nullptr;
  gui::MenuItem* properties_item_ = nullptr;
  gui::MenuItem* sync_item_ = nullptr;
  gui::MenuItem* compare_item_ = nullptr;

  filesystem::IFileSystem* fs_ = nullptr;
  TransferSites* sites_ = nullptr;
  ITransferAccess* access_ = nullptr;
  gui::NoticeDialog* notices_ = nullptr;
  Session session_ = Session::Disconnected;
  Site site_, waiting_site_;            // the server connected (or being connected) to; the one a question is being asked about
  String password_, waiting_password_;  // kept while connected, so that Reconnect does not ask again; never stored
  String user_name_;                    // who signed in (the site's user, or what the sign-in dialog was given)
  String remote_root_;                  // "/SFTP/host:port": where the server's folders are in fs_
  String trust_key_;
  Pending pending_ = Pending::None;
  PaneId pending_pane_ = kLocal;
  mutable PaneId last_active_ = kLocal;
  uint64_t seen_version_ = ~0ull;
  uint32_t seen_finished_ = 0;          // the transfers that were done or had failed when the queue was last seen empty
  uint32_t log_lines_ = 0;
  bool log_shown_ = true, queue_shown_ = true;
  bool has_login_ = false;            // user_name_ and password_ are to be signed in with
  bool close_confirmed_ = false, processing_events_ = false;
  // The engine's worker says "something changed" here; the interface thread then looks (see on_engine_changed()).
  uint32_t in_command_ = 0;   // (atomic) the interface is in the middle of something: it looks itself when it is done
  bool events_ = false;       // (atomic) there is something to look at
  bool dispatched_ = false;   // (atomic) process_events() is on its way
  struct Busy;                // marks in_command_ for a scope

  OpenFunction opener_ = nullptr;
  gui::Handler properties_;
  String properties_path_;
  void* opener_context_ = nullptr;
  String passphrase_, proxy_password_;  // of the key file and for the proxy, while connected; never stored by the window
  ByteBuffer key_bytes_;                // what the key file holds, while connecting
  ByteBuffer cert_bytes_;               // and its certificate, if a "-cert.pub" file lies beside it
  ByteBuffer agent_key_, agent_cert_;   // a key on its way into the key agent (while its passphrase is asked for)
  String agent_path_;
  String active_address_;               // the settings of FTP active mode
  uint16_t active_first_ = 0, active_last_ = 0;
  bool skip_vault_ = false;             // the master password was not given: the saved password is not used for this connection
  bool key_refused_ = false;
  uint32_t home_id_ = 0;                // the engine's number of the home folder lookup (0: none)
  bool sync_ = false, compare_ = false, mirroring_ = false;
  List<Edit> edits_;
  uint32_t edit_serial_ = 0, edit_asking_ = 0;
  uint64_t last_edit_check_us_ = 0;
  // What the workers and the interface share about a server's questions and its banner.
  mutable kernel::Mutex prompt_mutex_;
  Site home_site_;                      // (prompt_mutex_) the site whose home folder is being looked up
  List<TransferPrompt> prompts_;        // (prompt_mutex_) what the server asks
  String prompt_name_, prompt_instruction_;
  List<String> prompt_answers_;         // (prompt_mutex_)
  List<Stashed> stash_;                 // (prompt_mutex_) answers kept for the next try, where no thread can wait for them
  List<String> banners_;                // (prompt_mutex_)
  PromptState prompt_state_ = PromptState::None;   // (prompt_mutex_)
  uint32_t replay_round_ = 0;           // (prompt_mutex_)
  uint32_t prompt_round_ = 0;           // (prompt_mutex_)
  bool prompt_blocking_ = false;        // (prompt_mutex_) a worker waits for the answer
  uint32_t transfers_ = 2;              // the settings: files at once, and bytes a second by Direction (0: no limit)
  uint64_t limit_[2] = {0, 0};
  uint64_t rate_us_ = 0, rate_moved_[2] = {0, 0}, rate_[2] = {0, 0};   // how fast bytes move, measured once a second
  bool prompt_shown_ = false;
  bool expecting_prompt_ = false;       // (atomic) this window is making a connection, so a server's questions are its to answer
};

}  // namespace desktop
