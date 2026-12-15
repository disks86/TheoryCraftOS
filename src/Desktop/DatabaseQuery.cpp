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

#include "Desktop/DatabaseQuery.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Kernel/Clipboard.hpp"
#include "Utility/ByteBuffer.hpp"

namespace desktop {

using namespace gui;
using filesystem::IFile;
using filesystem::OpenMode;
using filesystem::Status;

namespace {

// The text with a leading '/' and no surrounding blanks.
bool normalize(StringView in, String* out) {
  in = in.trimmed();
  out->clear();
  if (in.empty()) return true;
  return (in[0] == '/' || out->push_back('/')) && out->append(in);
}

constexpr FileDialog::Filter kSqlFilters[] = {{"Queries", "sql;txt"}, {"All Files", "*"}};
constexpr FileDialog::Filter kCsvFilters[] = {{"Spreadsheets", "csv"}, {"All Files", "*"}};
constexpr char kSettings[] = "database-query";

enum Tool : uint32_t { kToolNewConnection, kToolRefresh, kToolNewQuery, kToolOpen, kToolSave, kToolRunStatement, kToolRunScript, kToolStop };
constexpr StringView kToolShortcuts[DatabaseQuery::kToolCount] = {"", "", "Ctrl+N", "Ctrl+O", "Ctrl+S", "Ctrl+Enter", "F5", "Shift+F5"};

uint32_t g_queries = 0;   // numbers the new queries: "Query 1", "Query 2"...

}  // namespace

bool DatabaseQuery::is_sql_name(StringView name) { return name.size() >= 5 && name.substr(name.size() - 4).equals_ignore_case(".sql"); }

DatabaseQuery::DatabaseQuery(allocators::IAllocator& allocator)
    : DocumentFrame(allocator, "Database", "Query", &g_queries),
      menu_(allocator),
      results_menu_(allocator),
      source_menu_(allocator),
      place_menu_(allocator),
      object_menu_(allocator),
      items_(allocator),
      tool_bar_(allocator),
      tools_{ToolButton(allocator, ToolGlyph::NewConnection), ToolButton(allocator, ToolGlyph::Refresh),   ToolButton(allocator, ToolGlyph::NewQuery), ToolButton(allocator, ToolGlyph::Open),
             ToolButton(allocator, ToolGlyph::Save),          ToolButton(allocator, ToolGlyph::RunStatement), ToolButton(allocator, ToolGlyph::RunScript), ToolButton(allocator, ToolGlyph::Stop)},
      tool_gaps_{Panel(allocator), Panel(allocator), Panel(allocator)},
      connection_label_(allocator),
      database_label_(allocator),
      connection_(allocator),
      connection_ids_(allocator),
      shown_status_(allocator),
      status_bar_(allocator),
      status_(allocator),
      info_(allocator),
      split_(allocator, Orientation::Horizontal),
      navigator_(allocator, *this),
      tabs_(allocator),
      pages_(allocator),
      retired_(allocator),
      connection_dialog_(allocator),
      password_dialog_(allocator),
      delete_ask_(allocator),
      waiting_(allocator),
      password_note_(allocator) {
  set_bounds({70, 40, 860, 580});
  set_padding(Insets::all(4));
  set_minimize_enabled(true);

  build_menus();
  build_tools();

  status_bar_.set_style(PanelStyle::Sunken);
  status_bar_.set_dock(DockStyle::Bottom);
  status_bar_.set_size(0, 22);
  info_.set_dock(DockStyle::Right);
  info_.set_size(260, 0);
  status_.set_dock(DockStyle::Fill);
  status_bar_.add(&info_);
  status_bar_.add(&status_);

  navigator_.set_menus(&source_menu_, &place_menu_, &object_menu_);
  navigator_.tree().on_selection_changed(immediate<&DatabaseQuery::update_state>());
  tabs_.set_closable(true);
  tabs_.on_close({&DatabaseQuery::on_tab_close, this});
  tabs_.on_selection_changed(immediate<&DatabaseQuery::tab_chosen>());
  split_.set_dock(DockStyle::Fill);
  split_.set_position(230);
  split_.set_minimums(120, 240);
  split_.set_panes(&navigator_, &tabs_);
  split_.on_moved(handler<&DatabaseQuery::remember_split>());

  delete_ask_.on_result(handler<&DatabaseQuery::delete_answered>());

  add(&menu_);
  add(&tool_bar_);
  add(&status_bar_);
  add(&split_);   // Fill goes last

  static_cast<void>(add_query(0, StringView()));
  update_state();
  say("Open a connection in the tree, or make a new one.");
}

DatabaseQuery::~DatabaseQuery() {
  // Everything is asked to stop before the first part waits for its thread to end.
  navigator_.interrupt();
  for (auto& page : pages_) page->stop();
  for (auto& page : retired_) page->stop();
}

void DatabaseQuery::note_item(Command command, MenuItem* item) {
  if (item) static_cast<void>(items_.push_back({command, item}));
}

void DatabaseQuery::enable(Command command, bool enabled) {
  for (const Entry& e : items_)
    if (e.command == command && e.item->enabled() != enabled) e.item->set_enabled(enabled);
}

void DatabaseQuery::check(Command command, bool checked) {
  for (const Entry& e : items_)
    if (e.command == command) e.item->set_checked(checked);
}

void DatabaseQuery::build_menus() {
  menu_.set_dock(DockStyle::Top);
  menu_.set_size(0, 22);
  menu_.on_opening(immediate<&DatabaseQuery::update_state>());
  if (Menu* file = menu_.add_menu("File")) {
    file->add_item("New Query", handler<&DatabaseQuery::new_query>(), "Ctrl+N");
    note_item(kOpen, file->add_item("Open...", handler<&DatabaseQuery::ask_open>(), "Ctrl+O"));
    note_item(kSave, file->add_item("Save", handler<&DatabaseQuery::save_now>(), "Ctrl+S"));
    note_item(kSaveAs, file->add_item("Save As...", handler<&DatabaseQuery::ask_save_as>(), "Ctrl+Shift+S"));
    file->add_separator();
    note_item(kExport, file->add_item("Export Results...", handler<&DatabaseQuery::ask_export>()));
    file->add_separator();
    file->add_item("Close Query", handler<&DatabaseQuery::close_query_now>(), "Ctrl+W");
    file->add_item("Exit", handler<&DatabaseQuery::exit_now>());
  }
  if (Menu* edit = menu_.add_menu("Edit")) {
    note_item(kUndo, edit->add_item("Undo", handler<&DatabaseQuery::undo>(), "Ctrl+Z"));
    note_item(kRedo, edit->add_item("Redo", handler<&DatabaseQuery::redo>(), "Ctrl+Y"));
    edit->add_separator();
    note_item(kCut, edit->add_item("Cut", handler<&DatabaseQuery::cut>(), "Ctrl+X"));
    note_item(kCopy, edit->add_item("Copy", handler<&DatabaseQuery::copy>(), "Ctrl+C"));
    note_item(kPaste, edit->add_item("Paste", handler<&DatabaseQuery::paste>(), "Ctrl+V"));
    note_item(kDelete, edit->add_item("Delete", handler<&DatabaseQuery::erase>(), "Del"));
    edit->add_separator();
    edit->add_item("Select All", handler<&DatabaseQuery::select_all>(), "Ctrl+A");
    edit->add_separator();
    note_item(kCopyResults, edit->add_item("Copy Results", handler<&DatabaseQuery::copy_results_now>()));
  }
  if (Menu* view = menu_.add_menu("View")) {
    note_item(kShowTree, view->add_item("Connections", handler<&DatabaseQuery::toggle_tree>()));
    note_item(kShowSystem, view->add_item("System Objects", handler<&DatabaseQuery::toggle_system>()));
    view->add_separator();
    note_item(kRefresh, view->add_item("Refresh", handler<&DatabaseQuery::refresh_now>()));
  }
  if (Menu* query = menu_.add_menu("Query")) {
    note_item(kRunStatement, query->add_item("Run Statement", immediate<&DatabaseQuery::run_statement_now>(), "Ctrl+Enter"));
    note_item(kRunScript, query->add_item("Run Script", immediate<&DatabaseQuery::run_script_now>(), "F5"));
    note_item(kStop, query->add_item("Stop", immediate<&DatabaseQuery::stop>(), "Shift+F5"));
    query->add_separator();
    note_item(kCommit, query->add_item("Commit", handler<&DatabaseQuery::commit_now>()));
    note_item(kRollBack, query->add_item("Roll Back", handler<&DatabaseQuery::roll_back_now>()));
    query->add_separator();
    note_item(kDisconnectQuery, query->add_item("Disconnect", handler<&DatabaseQuery::disconnect_query>()));
  }
  if (Menu* connection = menu_.add_menu("Connection")) {
    note_item(kNewConnection, connection->add_item("New Connection...", handler<&DatabaseQuery::new_connection>()));
    note_item(kEditConnection, connection->add_item("Edit Connection...", handler<&DatabaseQuery::edit_connection>()));
    note_item(kDeleteConnection, connection->add_item("Delete Connection...", handler<&DatabaseQuery::delete_connection>()));
    connection->add_separator();
    note_item(kConnect, connection->add_item("Connect", handler<&DatabaseQuery::connect_now>()));
    note_item(kDisconnect, connection->add_item("Disconnect", handler<&DatabaseQuery::disconnect_now>()));
    connection->add_separator();
    note_item(kViewRows, connection->add_item("View Rows", handler<&DatabaseQuery::view_rows_now>()));
    note_item(kViewDefinition, connection->add_item("View Definition", handler<&DatabaseQuery::view_definition_now>()));
    note_item(kCopyName, connection->add_item("Copy Name", handler<&DatabaseQuery::copy_name>()));
  }
  if (Menu* help = menu_.add_menu("Help")) help->add_item("About Database", handler<&DatabaseQuery::about>());

  // The menu of a table of results, and those of the tree: the same commands again, where the thing they are about is.
  note_item(kCopyResults, results_menu_.add_item("Copy Results", handler<&DatabaseQuery::copy_results_now>()));
  note_item(kExport, results_menu_.add_item("Export Results...", handler<&DatabaseQuery::ask_export>()));

  note_item(kConnect, source_menu_.add_item("Connect", handler<&DatabaseQuery::connect_now>()));
  note_item(kDisconnect, source_menu_.add_item("Disconnect", handler<&DatabaseQuery::disconnect_now>()));
  source_menu_.add_separator();
  source_menu_.add_item("New Query", handler<&DatabaseQuery::new_query>());
  note_item(kRefresh, source_menu_.add_item("Refresh", handler<&DatabaseQuery::refresh_now>()));
  note_item(kCopyName, source_menu_.add_item("Copy Name", handler<&DatabaseQuery::copy_name>()));
  source_menu_.add_separator();
  note_item(kEditConnection, source_menu_.add_item("Edit Connection...", handler<&DatabaseQuery::edit_connection>()));
  note_item(kDeleteConnection, source_menu_.add_item("Delete Connection...", handler<&DatabaseQuery::delete_connection>()));

  place_menu_.add_item("New Query", handler<&DatabaseQuery::new_query>());
  note_item(kRefresh, place_menu_.add_item("Refresh", handler<&DatabaseQuery::refresh_now>()));
  note_item(kCopyName, place_menu_.add_item("Copy Name", handler<&DatabaseQuery::copy_name>()));

  note_item(kViewRows, object_menu_.add_item("View Rows", handler<&DatabaseQuery::view_rows_now>()));
  note_item(kViewDefinition, object_menu_.add_item("View Definition", handler<&DatabaseQuery::view_definition_now>()));
  object_menu_.add_separator();
  object_menu_.add_item("New Query", handler<&DatabaseQuery::new_query>());
  note_item(kRefresh, object_menu_.add_item("Refresh", handler<&DatabaseQuery::refresh_now>()));
  note_item(kCopyName, object_menu_.add_item("Copy Name", handler<&DatabaseQuery::copy_name>()));
  ContextMenu* const menus[] = {&results_menu_, &source_menu_, &place_menu_, &object_menu_};
  for (ContextMenu* menu : menus) menu->on_opening(immediate<&DatabaseQuery::update_state>());
}

// The tool bar: a few commands of the menus as buttons, then where the query in front runs.
void DatabaseQuery::build_tools() {
  tool_bar_.set_dock(DockStyle::Top);
  tool_bar_.set_size(0, 28);
  tool_bar_.set_padding(Insets::all(2));
  const Handler clicks[kToolCount] = {handler<&DatabaseQuery::new_connection>(), handler<&DatabaseQuery::refresh_now>(),         handler<&DatabaseQuery::new_query>(),
                                      handler<&DatabaseQuery::ask_open>(),       handler<&DatabaseQuery::save_now>(),            immediate<&DatabaseQuery::run_statement_now>(),
                                      immediate<&DatabaseQuery::run_script_now>(), immediate<&DatabaseQuery::stop>()};
  uint32_t gap = 0;
  for (uint32_t i = 0; i < kToolCount; ++i) {
    if (i == kToolNewQuery || i == kToolRunStatement) tool_bar_.add(&tool_gaps_[gap++]);
    tools_[i].on_click(clicks[i]);
    tools_[i].on_hint_changed(immediate<&DatabaseQuery::tool_hint>());
    tool_bar_.add(&tools_[i]);
  }
  for (Panel& panel : tool_gaps_) {
    panel.set_style(PanelStyle::Transparent);
    panel.set_size(10, 0);
  }
  tool_bar_.add(&tool_gaps_[gap]);
  connection_label_.set_text("Runs on:");
  connection_label_.set_size(72, 0);
  connection_.set_size(220, 0);
  connection_.on_selection_changed(immediate<&DatabaseQuery::connection_chosen>());
  database_label_.set_dock(DockStyle::Fill);
  tool_bar_.add(&connection_label_);
  tool_bar_.add(&connection_);
  tool_bar_.add(&database_label_);
}

// --- What it is given -------------------------------------------------------------------------------------------------------------------------------------

void DatabaseQuery::set_databases(database::DatabaseManager* databases) {
  databases_ = databases;
  update_state();
}

void DatabaseQuery::set_sources(DatabaseSources* sources) {
  if (sources == sources_) return;
  UiGuard lock(this);
  sources_ = sources;
  sources_version_ = 0;
  sync_sources();
}

void DatabaseQuery::set_settings(database::local::SystemSettings* settings) {
  if (settings == settings_) return;
  UiGuard lock(this);
  settings_ = settings;
  if (!settings) return;
  const int64_t width = settings->get_int(kSettings, "tree-width", 0);
  if (width > 0 && width < 4000) split_.set_position(static_cast<int32_t>(width));
  const int64_t last = settings->get_int(kSettings, "connection", 0);
  last_used_ = last > 0 && last <= static_cast<int64_t>(DatabaseSources::kSystemId) ? static_cast<uint32_t>(last) : 0;
  sync_sources();
}

void DatabaseQuery::set_file_system(filesystem::IFileSystem* fs) {
  fs_ = fs;
  connection_dialog_.set_file_system(fs);
  update_state();
}

void DatabaseQuery::set_notices(NoticeDialog* notices) {
  DocumentFrame::set_notices(notices);
  connection_dialog_.set_notices(notices);
}

void DatabaseQuery::set_clock(const uint64_t* now_us) {
  clock_ = now_us;
  navigator_.set_clock(now_us);
  connection_dialog_.set_clock(now_us);
}

// --- State ------------------------------------------------------------------------------------------------------------------------------------------------

// Everything the window shows about the query in front and the selected place of the tree: commands that cannot work now are disabled.
void DatabaseQuery::update_state() {
  UiGuard lock(this);
  if (pages_.empty()) return;
  DatabaseQueryPage& page = active();
  TextEditor& text = page.editor();
  const kernel::Clipboard* clip = clipboard();
  const bool table = page.shown_result() != nullptr, running = page.running(), bound = databases_ && sources_ && page.source() != 0;
  enable(kOpen, can_open());
  enable(kSave, can_save());
  enable(kSaveAs, can_open());
  enable(kExport, can_open() && table);
  enable(kUndo, text.can_undo());
  enable(kRedo, text.can_redo());
  enable(kCut, text.has_selection());
  enable(kCopy, text.has_selection());
  enable(kDelete, text.has_selection());
  enable(kPaste, clip && clip->has_text());
  enable(kCopyResults, table && clip);
  enable(kRunStatement, bound && !running);
  enable(kRunScript, bound && !running);
  enable(kStop, running);
  enable(kCommit, page.in_transaction() && !running);
  enable(kRollBack, page.in_transaction() && !running);
  enable(kDisconnectQuery, page.connected());

  const DatabaseNavigator::Place* place = navigator_.selected();
  using Kind = DatabaseNavigator::Kind;
  const bool own = place && place->source != DatabaseSources::kSystemId;
  const bool open = place && navigator_.source_connected(place->source);
  enable(kNewConnection, databases_ && sources_);
  enable(kEditConnection, databases_ && own);
  enable(kDeleteConnection, own);
  enable(kConnect, databases_ && place && !open);
  enable(kDisconnect, open);
  enable(kRefresh, open);
  enable(kViewRows, place && place->has_rows());
  enable(kViewDefinition, place && place->kind == Kind::Object);
  enable(kCopyName, clip && place && place->kind != Kind::Note && place->kind != Kind::Folder);
  check(kShowTree, navigator_.visible());
  check(kShowSystem, navigator_.show_system());

  const bool usable[kToolCount] = {databases_ && sources_, open, true, can_open(), can_save(), bound && !running, bound && !running, running};
  for (uint32_t i = 0; i < kToolCount; ++i)
    if (tools_[i].enabled() != usable[i]) tools_[i].set_enabled(usable[i]);

  // The tabs: a star marks a query with unsaved changes.
  for (uint32_t i = 0; i < pages_.count(); ++i) {
    String title(allocator());
    if ((!pages_[i]->editor().modified() || title.push_back('*')) && title.append(pages_[i]->name())) tabs_.set_page_title(i, title.view());
  }
  // The box that says where the query runs.
  int32_t chosen = -1;
  for (uint64_t i = 0; i < connection_ids_.count(); ++i)
    if (connection_ids_[i] == page.source()) chosen = static_cast<int32_t>(i);
  if (connection_.selected_index() != chosen) {
    syncing_ = true;
    connection_.set_selected_index(chosen);
    syncing_ = false;
  }
  connection_.set_enabled(!running && !connection_ids_.empty());
  String database(allocator());
  if (page.database().empty() || format_message(&database, "Database %1", page.database()))
    if (!database_label_.text().equals(database.view())) database_label_.set_text(database.view());
  // What the query says, when that is something new.
  if (&page != shown_page_ || !page.status().equals(shown_status_.view())) {
    shown_page_ = &page;
    static_cast<void>(shown_status_.assign(page.status()));
    if (!page.status().empty() || pages_.count() > 1) say(page.status());
  }
  if (!info_.text().equals(page.info())) info_.set_text(page.info());
}

// The calls of the workspace come from the threads of the tree and the queries as well, and these may still be at work when the window has just been
// closed. Without a window there is no UI lock, so nothing is touched then.
void DatabaseQuery::query_changed() {
  UiGuard lock(this);
  if (window()) update_state();
}

void DatabaseQuery::report(StringView text) {
  UiGuard lock(this);
  if (window()) say(text);
}

void DatabaseQuery::report_problem(StringView text) {
  UiGuard lock(this);
  if (window()) notify(NoticeKind::Error, text);
}

void DatabaseQuery::tool_hint() {
  UiGuard lock(this);
  for (uint32_t i = 0; i < kToolCount; ++i) {
    if (!tools_[i].wants_hint()) continue;
    String text(allocator());
    if (kToolShortcuts[i].empty()) static_cast<void>(text.assign(tools_[i].name()));
    else format_message(&text, "%1 (%2)", tools_[i].name(), kToolShortcuts[i]);
    say(text.view());
    hinting_ = true;
    return;
  }
  if (hinting_) say(active().status());
  hinting_ = false;
}

void DatabaseQuery::sync_sources() {
  UiGuard lock(this);
  if (!sources_ || sources_->version() == sources_version_) return;
  sources_version_ = sources_->version();
  navigator_.update_sources();
  syncing_ = true;
  connection_.clear_items();
  connection_ids_.clear();
  DatabaseSource source(allocator());
  for (uint32_t i = 0; i < sources_->count(); ++i)
    if (sources_->at(i, &source) && connection_ids_.push_back(source.id)) connection_.add_item(source.name.view());
  connection_.set_selected_index(-1);
  syncing_ = false;
  // Queries that have no connection yet get the usual one.
  uint32_t usual = 0;
  String database(allocator());
  default_binding(&usual, &database);
  for (auto& page : pages_)
    if (page->source() == 0 && usual) page->bind(usual, database.view());
  update_state();
}

void DatabaseQuery::connection_chosen() {
  const int32_t index = connection_.selected_index();
  if (syncing_ || index < 0 || static_cast<uint64_t>(index) >= connection_ids_.count()) return;
  active().bind(connection_ids_[static_cast<uint64_t>(index)], StringView());
}

void DatabaseQuery::default_binding(uint32_t* source, String* database) const {
  DatabaseSource known(allocator());
  database->clear();
  *source = 0;
  if (!sources_) return;
  const DatabaseNavigator::Place* place = navigator_.selected();
  const bool in_tree = place && navigator_.source_connected(place->source);   // (the first connection is selected from the start: that alone says nothing)
  if (in_tree) {
    *source = place->source;
    static_cast<void>(database->assign(place->database.view()));
  } else if (pages_.count() && pages_[active_index()]->source()) {
    *source = pages_[active_index()]->source();
    static_cast<void>(database->assign(pages_[active_index()]->database()));
  } else if (last_used_ && sources_->find(last_used_, &known)) {
    *source = last_used_;
  } else if (sources_->at(0, &known)) {
    *source = known.id;
  }
}

// --- The open queries -------------------------------------------------------------------------------------------------------------------------------------

// Closed queries whose work has ended go away.
void DatabaseQuery::sweep() {
  for (uint64_t i = retired_.count(); i > 0; --i)
    if (retired_[i - 1]->idle()) retired_.remove_at(i - 1);
}

DatabaseQueryPage* DatabaseQuery::add_query(uint32_t source, StringView database) {
  UiGuard lock(this);
  sweep();
  if (pages_.count() >= kMaxQueries) {
    say("Too many queries are open. Close one first.");
    return nullptr;
  }
  auto fresh = UniquePointer<DatabaseQueryPage>::make(allocator(), allocator(), *this, &results_menu_);
  if (!fresh || !pages_.reserve(pages_.count() + 1)) [[unlikely]] return nullptr;
  DatabaseQueryPage* page = fresh.get();
  page->bind(source, database);
  if (pages_.count() > 0) name_new_document();   // (the first one has the name the frame was made with)
  page->set_document(StringView(), document_name());
  if (!pages_.push_back(util::move(fresh))) [[unlikely]] return nullptr;
  const int32_t tab = tabs_.add_page(page->name(), page);
  if (tab < 0) [[unlikely]] {
    pages_.remove_at(pages_.count() - 1);
    return nullptr;
  }
  tabs_.select_page(tab);
  tab_chosen();
  return page;
}

void DatabaseQuery::tab_chosen() {
  UiGuard lock(this);
  if (pages_.empty() || static_cast<uint64_t>(active_index()) >= pages_.count()) return;
  show_document(active().path(), active().name());
  update_state();
}

void DatabaseQuery::select_query(uint32_t index) {
  UiGuard lock(this);
  tabs_.select_page(static_cast<int32_t>(index));
  tab_chosen();
}

void DatabaseQuery::drop_waiter(IPasswordWaiter* waiter) {
  for (uint64_t i = waiting_.count(); i > 0; --i)
    if (waiting_[i - 1].waiter == waiter) waiting_.remove_at(i - 1);
}

// The query leaves the window. What it runs is told to stop; it is destroyed later, so that nobody waits for a server here (and because the call may
// come from one of its own controls).
void DatabaseQuery::retire(uint32_t index) {
  UiGuard lock(this);
  if (!retired_.reserve(retired_.count() + 1)) [[unlikely]] return;
  UniquePointer<DatabaseQueryPage> page = util::move(pages_[index]);
  pages_.remove_at(index);
  if (shown_page_ == page.get()) shown_page_ = nullptr;
  drop_waiter(page.get());
  page->disconnect();
  DatabaseQueryPage* gone = page.get();
  static_cast<void>(retired_.push_back(util::move(page)));   // (the room was reserved)
  const int32_t tab = tabs_.index_of(gone);
  if (tab >= 0) tabs_.remove_page(static_cast<uint32_t>(tab));
}

void DatabaseQuery::remove_active() {
  UiGuard lock(this);
  sweep();
  const uint32_t source = active().source();
  String database(allocator());
  static_cast<void>(database.assign(active().database()));
  const uint32_t closing = active_index();
  if (pages_.count() == 1 && !add_query(source, database.view())) [[unlikely]] return;   // (there is always one: the new one comes after it)
  retire(closing);
  tab_chosen();
}

bool DatabaseQuery::new_document() {
  UiGuard lock(this);
  uint32_t source = 0;
  String database(allocator());
  default_binding(&source, &database);
  DatabaseQueryPage* page = add_query(source, database.view());
  if (!page) return false;
  if (Window* w = window()) w->set_focus(&page->editor());
  return true;
}

bool DatabaseQuery::close_query() {
  if (!ready_for(Next::CloseDocument)) return false;
  remove_active();
  return true;
}

void DatabaseQuery::on_tab_close(void* self, Control& page) {
  auto* q = static_cast<DatabaseQuery*>(self);
  UiGuard lock(q);
  const int32_t index = q->tabs_.index_of(&page);
  if (index < 0) return;   // (it was closed in the meantime)
  q->select_query(static_cast<uint32_t>(index));
  static_cast<void>(q->close_query());
}

bool DatabaseQuery::any_modified() const {
  bool modified = false;
  for (const auto& page : pages_) modified |= page->modified();
  return modified;
}

bool DatabaseQuery::open_paths(String* out) const {
  out->clear();
  const uint32_t front = active_index();
  bool ok = pages_.empty() || pages_[front]->path().empty() || out->append(pages_[front]->path());
  for (uint32_t i = 0; ok && i < pages_.count(); ++i)
    if (i != front && !pages_[i]->path().empty()) ok = (out->empty() || out->push_back('\n')) && out->append(pages_[i]->path());
  return ok;
}

int32_t DatabaseQuery::query_of(StringView path) const {
  for (uint32_t i = 0; i < pages_.count(); ++i)
    if (pages_[i]->path().equals(path)) return static_cast<int32_t>(i);
  return -1;
}

bool DatabaseQuery::idle() {
  UiGuard lock(this);
  bool quiet = navigator_.idle() && connection_dialog_.idle();
  for (auto& page : pages_) quiet = quiet && page->idle();
  for (auto& page : retired_) quiet = quiet && page->idle();
  return quiet;
}

// The window is gone: the sessions end with it, and should it be opened again it starts with an empty query.
void DatabaseQuery::window_closed(Window*) {
  UiGuard lock(this);
  while (!waiting_.empty()) {
    const Waiting w = waiting_[0];
    waiting_.remove_at(0);
    w.waiter->password_answered(w.source, false);
  }
  navigator_.stop_all();
  const uint32_t source = active().source();
  for (uint64_t i = pages_.count(); i > 1; --i) retire(static_cast<uint32_t>(i - 1));
  if (!add_query(source, StringView())) [[unlikely]] return;
  retire(0);
  tab_chosen();
}

bool DatabaseQuery::bring_up_unsaved() {
  UiGuard lock(this);
  if (active().modified()) return true;
  for (uint32_t i = 0; i < pages_.count(); ++i) {
    if (!pages_[i]->modified()) continue;
    select_query(i);
    return true;
  }
  return false;
}

void DatabaseQuery::closing_ended() {
  UiGuard lock(this);
  for (auto& page : pages_) page->set_discarded(false);
}

void DatabaseQuery::carry_out(Next next, StringView) {
  if (next == Next::CloseDocument) remove_active();
}

void DatabaseQuery::open_query(uint32_t source, StringView database, StringView sql, bool run) {
  UiGuard lock(this);
  if (!window() || !manager()) return;   // (the window was closed while the server was asked)
  DatabaseQueryPage* page = active().blank() ? &active() : add_query(source, database);
  if (!page) return;
  page->bind(source, database);
  page->editor().set_text(sql);
  page->editor().mark_saved();   // (made from the database: nothing is lost with it)
  update_state();
  if (run) static_cast<void>(page->run_script());
}

// --- Running ----------------------------------------------------------------------------------------------------------------------------------------------

bool DatabaseQuery::run_statement() {
  const bool started = active().run_statement();
  if (started) remember_connection();
  return started;
}

bool DatabaseQuery::run_script() {
  const bool started = active().run_script();
  if (started) remember_connection();
  return started;
}

void DatabaseQuery::remember_connection() {
  if (!settings_ || last_used_ == active().source()) return;
  last_used_ = active().source();
  settings_->set_int(kSettings, "connection", last_used_);
}

// --- Connections ------------------------------------------------------------------------------------------------------------------------------------------

void DatabaseQuery::new_connection() {
  if (!databases_ || !sources_ || !manager()) return;
  edited_ = 0;
  static_cast<void>(connection_dialog_.show(*manager(), *databases_, *sources_, 0, handler<&DatabaseQuery::connection_saved>()));
}

void DatabaseQuery::edit_connection() {
  UiGuard lock(this);
  const DatabaseNavigator::Place* place = navigator_.selected();
  if (!place || !databases_ || !sources_ || !manager() || place->source == DatabaseSources::kSystemId) return;
  edited_ = place->source;
  static_cast<void>(connection_dialog_.show(*manager(), *databases_, *sources_, edited_, handler<&DatabaseQuery::connection_saved>()));
}

void DatabaseQuery::connection_saved() {
  UiGuard lock(this);
  if (!connection_dialog_.accepted()) return;
  const uint32_t id = connection_dialog_.source_id();
  if (edited_) {   // what is open was made with the old values
    navigator_.disconnect_source(id);
    for (auto& page : pages_)
      if (page->source() == id) page->disconnect();
  }
  sync_sources();
  const int32_t node = navigator_.node_of_source(id);
  if (node < 0) return;
  navigator_.tree().select(node);
  if (!edited_) navigator_.connect_source();   // (a new one is made to be used)
  if (Window* w = window()) w->set_focus(&navigator_.tree());
}

void DatabaseQuery::delete_connection() {
  UiGuard lock(this);
  const DatabaseNavigator::Place* place = navigator_.selected();
  DatabaseSource source(allocator());
  if (!place || !sources_ || !manager() || delete_ask_.showing() || place->source == DatabaseSources::kSystemId || !sources_->find(place->source, &source)) return;
  deleting_ = source.id;
  String question(allocator());
  format_message(&question, "Delete the connection \"%1\"?", source.name.view());
  delete_ask_.set_texts("Delete Connection", question.view(), "The database itself is not changed.", "Delete", "Cancel");
  delete_ask_.set_default_choice(MessageDialog::Choice::Decline);
  static_cast<void>(delete_ask_.show(*manager()));
}

void DatabaseQuery::delete_answered() {
  UiGuard lock(this);
  if (!delete_ask_.accepted() || !sources_) return;
  navigator_.disconnect_source(deleting_);
  for (auto& page : pages_)
    if (page->source() == deleting_) page->disconnect();
  if (!sources_->remove(deleting_)) notify(NoticeKind::Error, "The connection could not be deleted. Try again when no transaction is open in the system database.");
  sync_sources();
}

void DatabaseQuery::disconnect_now() {
  UiGuard lock(this);
  const DatabaseNavigator::Place* place = navigator_.selected();
  if (!place) return;
  const uint32_t source = place->source;
  navigator_.disconnect_source(source);
  for (auto& page : pages_)
    if (page->source() == source) page->disconnect();
  say("Disconnected.");
  update_state();
}

void DatabaseQuery::copy_name() {
  UiGuard lock(this);
  const DatabaseNavigator::Place* place = navigator_.selected();
  kernel::Clipboard* clip = clipboard();
  if (!place || !clip) return;
  const StringView name = place->kind == DatabaseNavigator::Kind::Source ? navigator_.tree().node_text(navigator_.tree().selected()) : place->name.view();
  if (!name.empty() && clip->set_text(name)) say("Copied the name.");
}

void DatabaseQuery::toggle_tree() {
  UiGuard lock(this);
  navigator_.set_visible(!navigator_.visible());
  if (Window* w = window()) w->set_focus(navigator_.visible() ? static_cast<Control*>(&navigator_.tree()) : static_cast<Control*>(&editor()));
  update_state();
}

void DatabaseQuery::toggle_system() {
  navigator_.set_show_system(!navigator_.show_system());
  update_state();
}

void DatabaseQuery::remember_split() {
  if (settings_) settings_->set_int(kSettings, "tree-width", split_.position());
}

void DatabaseQuery::about() { show_about("Database shows what is in your databases, runs queries on them and shows what comes back. It is part of TheoryCraftOS."); }

// --- Passwords --------------------------------------------------------------------------------------------------------------------------------------------

void DatabaseQuery::ask_password(uint32_t source, StringView note, IPasswordWaiter& waiter) {
  UiGuard lock(this);
  if (!window() || !manager() || !waiting_.push_back({source, &waiter})) {
    waiter.password_answered(source, false);
    return;
  }
  static_cast<void>(password_note_.assign(note));
  next_password();
}

// One question at a time; everybody who waits for the password of the same connection is told the answer.
void DatabaseQuery::next_password() {
  UiGuard lock(this);
  while (!waiting_.empty() && !password_dialog_.showing()) {
    asked_ = waiting_[0].source;
    DatabaseSource source(allocator());
    const database::IDatabaseDriver* driver = nullptr;
    if (sources_ && databases_ && sources_->find(asked_, &source)) driver = databases_->find_driver(source.driver.view());
    const auto style = driver && !driver->login_fields().user_required ? CredentialsDialog::Style::PasswordOnly : CredentialsDialog::Style::Login;
    if (driver && manager() && password_dialog_.show(*manager(), source.name.view(), password_note_.view(), source.user.view(), handler<&DatabaseQuery::password_closed>(), style)) return;
    const Waiting first = waiting_[0];
    waiting_.remove_at(0);
    first.waiter->password_answered(first.source, false);
  }
}

void DatabaseQuery::password_closed() {
  UiGuard lock(this);
  const bool given = password_dialog_.accepted() && sources_;
  if (given) {
    DatabaseSource source(allocator());
    if (sources_->find(asked_, &source) && !password_dialog_.user().empty() && !source.user.view().equals(password_dialog_.user()) && source.user.assign(password_dialog_.user()) && !source.system) {
      sources_->save(source);   // (another user name: that is the connection's from now on)
      sync_sources();
    }
    sources_->set_password(asked_, password_dialog_.password());
  }
  password_dialog_.clear();
  List<Waiting> told(allocator());
  for (uint64_t i = 0; i < waiting_.count();) {
    if (waiting_[i].source != asked_) {
      ++i;
      continue;
    }
    static_cast<void>(told.push_back(waiting_[i]));
    waiting_.remove_at(i);
  }
  password_note_.clear();
  for (const Waiting& w : told) w.waiter->password_answered(w.source, given);
  next_password();
}

// --- Results ----------------------------------------------------------------------------------------------------------------------------------------------

bool DatabaseQuery::copy_results() {
  UiGuard lock(this);
  kernel::Clipboard* clip = clipboard();
  const DatabaseResultPane* pane = active().shown_result();
  if (!pane || !clip) return false;   // (the menu items are disabled then)
  String text(allocator());
  if (!pane->to_text(&text) || !clip->set_text(text.view())) {
    notify(NoticeKind::Error, "The results are too large for the clipboard, so nothing was copied. Use Export Results in the File menu to save them in a file.");
    return false;
  }
  say("Copied the results.");
  return true;
}

bool DatabaseQuery::export_csv(StringView requested) {
  String path(allocator()), csv(allocator());
  {
    UiGuard lock(this);
    const DatabaseResultPane* pane = active().shown_result();
    if (!pane || !normalize(requested, &path) || path.empty()) return false;   // (Export Results is disabled without a table)
    if (!pane->to_csv(&csv)) [[unlikely]] {
      notify(NoticeKind::Error, "There is not enough memory to export the results. Close something you do not need and try again.");
      return false;
    }
  }
  if (!write_text(path.view(), csv.view())) return false;
  String message(allocator());
  format_message(&message, "Exported the results to \"%1\".", name_of(path.view()));
  say(message.view());
  return true;
}

void DatabaseQuery::ask_export() {
  if (!can_open() || !manager() || !active().shown_result()) return;   // (the menu item is disabled then)
  if (!dialog_->show(*manager(), FileDialog::Mode::Save, "Export Results", kCsvFilters, 2, StringView(), handler<&DatabaseQuery::export_picked>()))
    say("The Export Results dialog is already open for another window.");
}

void DatabaseQuery::export_picked() {
  if (dialog_->accepted()) export_csv(dialog_->selected_path());
}

// --- SQL files --------------------------------------------------------------------------------------------------------------------------------------------

bool DatabaseQuery::read_text(StringView path, String* out) {
  if (!fs_) {
    say("There is no disk to open files from.");
    return false;
  }
  const StringView name = name_of(path);
  UniquePointer<IFile> file;
  Status status = fs_->open_file(path, OpenMode::Read, &file);
  if (status != Status::Ok) {
    notify(NoticeKind::Error, "\"%1\" could not be opened. %2", name, file_advice(status, false));
    return false;
  }
  const uint64_t size = file->size();
  if (size > kMaxFileBytes) {
    notify(NoticeKind::Error, "\"%1\" is too large for Database, which opens queries of up to 1 MB. Open it with another program.", name);
    return false;
  }
  ByteBuffer bytes(allocator());
  uint64_t got = 0;
  status = !bytes.put_zeros(size) ? Status::OutOfMemory : size ? file->read(0, bytes.writable_view(), &got) : Status::Ok;
  file.reset();
  out->clear();
  bool ok = status == Status::Ok && got <= size && out->reserve(got);
  if (ok)
    for (const uint8_t b : bytes.view().first(got))
      if (b != '\r') ok = ok && out->push_back(static_cast<char>(b));
  if (!ok) notify(NoticeKind::Error, "\"%1\" could not be opened. %2", name, file_advice(status == Status::Ok ? Status::OutOfMemory : status, false));
  return ok;
}

bool DatabaseQuery::write_text(StringView path, StringView text) {
  if (!fs_) {
    say("There is no disk to save files on.");
    return false;
  }
  UniquePointer<IFile> file;
  Status status = fs_->open_file(path, OpenMode::CreateTruncate, &file);
  uint64_t done = 0;
  while (status == Status::Ok && done < text.size()) {
    uint64_t written = 0;
    const StringView rest = text.substr(done);
    status = file->write(done, ConstByteView(reinterpret_cast<const uint8_t*>(rest.data()), rest.size()), &written);   // (text as the bytes it is made of)
    if (status == Status::Ok && written == 0) [[unlikely]] status = Status::IoError;
    done += written;
  }
  if (status == Status::Ok) status = file->flush();
  file.reset();
  if (status != Status::Ok) {
    notify(NoticeKind::Error, "\"%1\" could not be saved. %2", name_of(path), file_advice(status, true));
    return false;
  }
  fs_->flush();
  return true;
}

void DatabaseQuery::ask_open() {
  if (!can_open() || !manager()) return;   // (the menu item is disabled then)
  String start(allocator());
  dialog_start(fs_, filesystem::layout::kDocuments, ".sql", false, &start);
  if (!dialog_->show(*manager(), FileDialog::Mode::Open, "Open", kSqlFilters, 2, start.view(), handler<&DatabaseQuery::open_picked>()))
    say("The Open dialog is already open for another window.");
}

void DatabaseQuery::open_picked() {
  if (dialog_->accepted()) open_file(dialog_->selected_path());
}

void DatabaseQuery::ask_save_as() {
  if (!can_open() || !manager()) {
    save_abandoned();
    return;
  }
  String start(allocator());
  dialog_start(fs_, filesystem::layout::kDocuments, ".sql", true, &start);
  if (!dialog_->show(*manager(), FileDialog::Mode::Save, "Save As", kSqlFilters, 2, start.view(), handler<&DatabaseQuery::save_picked>())) {
    save_abandoned();
    say("The Save As dialog is already open for another window.");
  }
}

void DatabaseQuery::save_picked() {
  if (dialog_->accepted()) save_file(dialog_->selected_path());
  else save_abandoned();
}

bool DatabaseQuery::open_file(StringView requested) {
  String path(allocator()), text(allocator());
  if (!normalize(requested, &path) || path.empty()) return false;
  {
    UiGuard lock(this);
    const int32_t known = query_of(path.view());
    if (known >= 0) {
      select_query(static_cast<uint32_t>(known));
      return true;
    }
  }
  if (!read_text(path.view(), &text)) return false;
  UiGuard lock(this);
  DatabaseQueryPage* page = active().blank() ? &active() : add_query(active().source(), active().database());
  if (!page) return false;
  page->editor().set_text(text.view());
  page->editor().mark_saved();
  name_document(path.view());
  page->set_document(this->path(), document_name());
  update_state();
  String message(allocator());
  format_message(&message, "Opened \"%1\".", document_name());
  say(message.view());
  return true;
}

bool DatabaseQuery::save_file(StringView requested) {
  String path(allocator());
  if (!normalize(requested.empty() ? this->path() : requested, &path) || path.empty()) {
    ask_save_as();   // nowhere to save to yet: the same as Save As
    return false;
  }
  if (!write_text(path.view(), editor().text())) {
    save_abandoned();
    return false;
  }
  {
    UiGuard lock(this);
    name_document(path.view());
    active().set_document(this->path(), document_name());
    editor().mark_saved();
    update_state();
    String message(allocator());
    format_message(&message, "Saved \"%1\".", document_name());
    say(message.view());
  }
  document_saved();   // (what waited for the save - closing the query or the window - goes ahead)
  return true;
}

// --- Keys -------------------------------------------------------------------------------------------------------------------------------------------------

bool DatabaseQuery::on_key(const KeyArgs& args) {
  namespace key = hardware::key;
  const bool control = args.modifiers & hardware::modifier::kControl, shift = args.modifiers & hardware::modifier::kShift;
  if (args.usage == key::kF1 + 4) {   // F5
    if (shift) stop();
    else run_script();
    return true;
  }
  if (control) {
    switch (args.usage) {
      case key::kEnter: run_statement(); return true;
      case key::kA + 17: run_script(); return true;    // R
      case key::kA + 13: new_document(); return true;  // N
      case key::kA + 14: ask_open(); return true;      // O
      case key::kA + 18:                               // S
        if (shift) ask_save_as();
        else if (can_save()) save_file();
        return true;
      case key::kA + 22: close_query(); return true;   // W
      default: break;
    }
  }
  return Frame::on_key(args);
}

}  // namespace desktop
