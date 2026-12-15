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

// The Database window: on the left a tree of the saved connections with what their servers hold (see DatabaseNavigator), on the right the open queries, a
// tab for each, with the SQL on top and the answers in a panel at the bottom (see DatabaseQueryPage). The bars between them can be dragged.
//
// A connection is made by opening it in the tree (or Connect) and by running a query on it. File > New Query opens a query on the connection the tree
// shows as selected; the box in the tool bar says on which connection the query in front runs, and changes it. Ctrl+Enter (Run Statement) runs the
// statement the caret is in, or the selected text; F5 or Ctrl+R (Run Script) runs all of it, statement by statement. Queries run on threads of their own,
// so several can run at once while the window stays alive, and Stop ends the one in front. View Rows and View Definition show a table of the tree.
//
// File: New Query, Open, Save, Save As (the SQL as plain text), Export Results (the table in front as a spreadsheet file), Close Query, Exit. Edit:
// Undo ... Select All, Copy Results. Query: Run Statement, Run Script, Stop, Commit, Roll Back, Disconnect. Connection: what can be done with what is
// selected in the tree. View: the tree on or off, the servers' own objects. Commands that cannot work right now are disabled. The title is that of the
// query in front ("Query 1 - Database"); a query with unsaved changes asks Save / Don't Save / Cancel before it goes, and closing the window asks
// for each of them (see DocumentFrame). Which databases can be reached depends on the drivers in the DatabaseManager it is given.
#pragma once
#include "Database/DatabaseManager.hpp"
#include "Database/Local/SystemSettings.hpp"
#include "Desktop/CredentialsDialog.hpp"
#include "Desktop/DatabaseConnectionDialog.hpp"
#include "Desktop/DatabaseNavigator.hpp"
#include "Desktop/DatabaseQueryPage.hpp"
#include "Desktop/DocumentFrame.hpp"
#include "Desktop/FileDialog.hpp"
#include "Desktop/StackPanel.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Gui/Controls/ContextMenu.hpp"
#include "Gui/Controls/DropDown.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/Menu.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/SplitView.hpp"
#include "Gui/Controls/TabControl.hpp"
#include "Gui/Controls/ToolButton.hpp"

namespace desktop {

class DatabaseQuery final : public DocumentFrame, public IDatabaseWorkspace {
 public:
  static constexpr uint64_t kMaxFileBytes = gui::TextEditor::kDefaultMaxLength;
  static constexpr uint32_t kMaxQueries = 64;
  static constexpr uint32_t kToolCount = 8;

  explicit DatabaseQuery(allocators::IAllocator& allocator);
  ~DatabaseQuery();

  // The databases that can be connected to (nullptr: none) and the saved connections. They must outlive the window.
  void set_databases(database::DatabaseManager* databases);
  void set_sources(DatabaseSources* sources);
  // Where the window keeps its layout and the connection used last (may be nullptr).
  void set_settings(database::local::SystemSettings* settings);
  // The filesystem SQL files are opened from and saved to (nullptr: none).
  void set_file_system(filesystem::IFileSystem* fs);
  void set_file_dialog(FileDialog* dialog) { dialog_ = dialog; }
  void set_notices(gui::NoticeDialog* notices);
  // Statements are timed, and double clicks told from single ones, with this clock (microseconds of uptime).
  void set_clock(const uint64_t* now_us);

  // Does the file name say it is SQL (a .sql)?
  static bool is_sql_name(StringView name);

  // --- The open queries (there is always at least one)
  uint32_t query_count() const { return static_cast<uint32_t>(pages_.count()); }
  DatabaseQueryPage& query(uint32_t index) { return *pages_[index]; }
  DatabaseQueryPage& active() { return *pages_[active_index()]; }
  void select_query(uint32_t index);
  // Opens an empty query on the connection that is selected in the tree (else the one of the query in front).
  bool new_document();
  // Closes the query in front, after asking about unsaved changes. The window then has the next one, or a new empty one.
  bool close_query();
  // Whether any query has changes that are not saved, and the paths of the files that are open, one on a line, the one in front first.
  bool any_modified() const;
  [[nodiscard]] bool open_paths(String* out) const;
  // The query that shows a file, or -1.
  int32_t query_of(StringView path) const;

  // --- The query in front
  gui::TextEditor& editor() { return active().editor(); }
  bool run_statement();
  bool run_script();
  void stop() { active().stop(); }

  // --- SQL files
  // Shows the file in a query of its own (the one that has it already; an empty one is used).
  bool open_file(StringView path);
  bool save_file(StringView path = StringView());
  void ask_open();
  void ask_save_as();
  void ask_export();
  // Writes the table in front as CSV (the column names first) to `path`.
  bool export_csv(StringView path);
  // The table in front as tab separated text on the clipboard.
  bool copy_results();

  // Nothing of it is at work: it can be destroyed without waiting for a server.
  bool idle();

  // --- The parts (for tests)
  DatabaseNavigator& navigator() { return navigator_; }
  gui::TabControl& tabs() { return tabs_; }
  gui::SplitView& split() { return split_; }
  gui::DropDown& connection_box() { return connection_; }
  gui::ToolButton& tool(uint32_t index) { return tools_[index]; }
  gui::Label& status_label() { return status_; }
  gui::Label& info_label() { return info_; }
  gui::MenuBar& menu_bar() { return menu_; }
  gui::ContextMenu& results_menu() { return results_menu_; }
  gui::ContextMenu& source_menu() { return source_menu_; }
  gui::ContextMenu& place_menu() { return place_menu_; }
  gui::ContextMenu& object_menu() { return object_menu_; }
  DatabaseConnectionDialog& connection_dialog() { return connection_dialog_; }
  CredentialsDialog& password_dialog() { return password_dialog_; }
  gui::MessageDialog& delete_question() { return delete_ask_; }

  bool accepts_drop(StringView text, int32_t, int32_t, const gui::Control*) const override { return fs_ && !text.empty() && text[0] == '/'; }
  void on_drop(StringView text, int32_t, int32_t, const gui::Control*) override { open_file(text); }
  bool on_key(const gui::KeyArgs& args) override;
  void on_descendant_pressed(gui::Control*) override { sync_sources(); }   // (another window may have changed the connections)
  gui::Control* initial_focus() override { return &active().editor(); }

  // --- IDatabaseWorkspace
  database::DatabaseManager* databases() override { return databases_; }
  DatabaseSources* sources() override { return sources_; }
  uint64_t now_us() const override { return clock_ ? __atomic_load_n(clock_, __ATOMIC_RELAXED) : 0; }
  void ask_password(uint32_t source, StringView note, IPasswordWaiter& waiter) override;
  void open_query(uint32_t source, StringView database, StringView sql, bool run) override;
  void query_changed() override;
  void report(StringView text) override;
  void report_problem(StringView text) override;

 protected:
  void window_closed(gui::Window* window) override;
  bool document_modified() const override { return pages_.count() && pages_[active_index()]->modified(); }
  bool save_document() override { return save_file(); }
  void carry_out(Next next, StringView path) override;
  void say(StringView text) override { status_.set_text(text); }
  bool several_documents() const override { return true; }
  bool bring_up_unsaved() override;
  void discard_changes() override { active().set_discarded(true); }
  void closing_ended() override;

 private:
  struct Waiting {
    uint32_t source;
    IPasswordWaiter* waiter;
  };
  template <auto Method>
  static void call(void* self, gui::Control&) { (static_cast<DatabaseQuery*>(self)->*Method)(); }
  template <auto Method>
  gui::Handler handler() { return {&call<Method>, this}; }
  template <auto Method>
  gui::Handler immediate() { return gui::Handler::immediate(&call<Method>, this); }

  uint32_t active_index() const { const int32_t i = tabs_.selected_page(); return i > 0 ? static_cast<uint32_t>(i) : 0; }
  DatabaseQueryPage* add_query(uint32_t source, StringView database);
  void remove_active();
  void retire(uint32_t index);
  void sweep();
  void drop_waiter(IPasswordWaiter* waiter);
  void tab_chosen();
  static void on_tab_close(void* self, gui::Control& page);

  void build_menus();
  void build_tools();
  void update_state();
  void tool_hint();
  void sync_sources();
  void connection_chosen();
  // Where a new query goes: the selected place of the tree, else the query in front, else the connection used last.
  void default_binding(uint32_t* source, String* database) const;

  void new_query() { static_cast<void>(new_document()); }
  void save_now() { static_cast<void>(save_file()); }
  void close_query_now() { static_cast<void>(close_query()); }
  void exit_now() { exit_requested(); }
  void undo() { editor().undo(); }
  void redo() { editor().redo(); }
  void cut() { editor().cut_selection(); }
  void copy() { editor().copy_selection(); }
  void paste() { editor().paste(); }
  void erase() { editor().delete_selection(); }
  void select_all() { editor().select_all(); }
  void copy_results_now() { static_cast<void>(copy_results()); }
  void run_statement_now() { static_cast<void>(run_statement()); }
  void run_script_now() { static_cast<void>(run_script()); }
  void commit_now() { static_cast<void>(active().commit()); }
  void roll_back_now() { static_cast<void>(active().roll_back()); }
  void disconnect_query() { active().disconnect(); }
  void about();

  void new_connection();
  void edit_connection();
  void delete_connection();
  void delete_answered();
  void connection_saved();
  void connect_now() { navigator_.connect_source(); }
  void disconnect_now();
  void refresh_now() { navigator_.refresh(); }
  void view_rows_now() { navigator_.view_rows(); }
  void view_definition_now() { navigator_.view_definition(); }
  void copy_name();
  void toggle_tree();
  void toggle_system();
  void remember_split();
  void remember_connection();

  void next_password();
  void password_closed();

  bool can_open() const { return dialog_ && fs_; }
  bool can_save() const { return fs_ && (!path().empty() || dialog_); }
  void open_picked();
  void save_picked();
  void export_picked();
  bool read_text(StringView path, String* out);
  bool write_text(StringView path, StringView text);

  database::DatabaseManager* databases_ = nullptr;
  DatabaseSources* sources_ = nullptr;
  database::local::SystemSettings* settings_ = nullptr;
  filesystem::IFileSystem* fs_ = nullptr;
  FileDialog* dialog_ = nullptr;
  const uint64_t* clock_ = nullptr;
  uint64_t sources_version_ = 0;

  gui::MenuBar menu_;
  gui::ContextMenu results_menu_, source_menu_, place_menu_, object_menu_;
  // The menu items that are not always available. (The same command can be in the menu bar and in context menus.)
  enum Command : uint8_t {
    kOpen, kSave, kSaveAs, kExport, kUndo, kRedo, kCut, kCopy, kPaste, kDelete, kCopyResults, kRunStatement, kRunScript, kStop, kCommit, kRollBack, kDisconnectQuery,
    kNewConnection, kEditConnection, kDeleteConnection, kConnect, kDisconnect, kRefresh, kViewRows, kViewDefinition, kCopyName, kShowTree, kShowSystem, kCommandCount
  };
  struct Entry {
    Command command;
    gui::MenuItem* item;
  };
  List<Entry> items_;
  void note_item(Command command, gui::MenuItem* item);
  void enable(Command command, bool enabled);
  void check(Command command, bool checked);

  StackRow tool_bar_;
  gui::ToolButton tools_[kToolCount];
  gui::Panel tool_gaps_[3];
  gui::Label connection_label_, database_label_;
  gui::DropDown connection_;
  List<uint32_t> connection_ids_;   // what the entries of the box stand for
  bool syncing_ = false;
  String shown_status_;             // what the query in front last said here
  const DatabaseQueryPage* shown_page_ = nullptr;
  uint32_t last_used_ = 0;          // the connection the settings remember
  bool hinting_ = false;            // the status bar says what a tool button does

  gui::Panel status_bar_;
  gui::Label status_, info_;
  gui::SplitView split_;
  DatabaseNavigator navigator_;
  gui::TabControl tabs_;
  List<UniquePointer<DatabaseQueryPage>> pages_;     // in the order of the tabs
  List<UniquePointer<DatabaseQueryPage>> retired_;   // closed, and destroyed when what they run has ended

  DatabaseConnectionDialog connection_dialog_;
  CredentialsDialog password_dialog_;
  gui::MessageDialog delete_ask_;
  uint32_t deleting_ = 0;
  uint32_t edited_ = 0;
  List<Waiting> waiting_;           // for the password
  String password_note_;
  uint32_t asked_ = 0;              // the connection password_dialog_ is about
};

}  // namespace desktop
