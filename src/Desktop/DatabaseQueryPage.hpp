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

// One open query of the Database window: the SQL on top, the answer at the bottom, and a bar between them to share the room out. The bottom has a tab
// with a table for every answer that has rows ("Result 1", "Result 2"...) and the tab "Messages", a log of what was run, what each statement did and
// what went wrong.
//
// A query has a connection to the database of its own (a transaction or a temporary table in one query is nothing to the others), made when the first
// statement is run and kept until the query is closed, disconnected or pointed at another database. Everything that waits for the database is done on
// the query's own thread: one query that takes an hour holds up neither the window nor the other queries. stop() asks the database to give up.
#pragma once
#include "Desktop/DatabaseWorkspace.hpp"
#include "Desktop/HandlerThread.hpp"
#include "Gui/Controls/ContextMenu.hpp"
#include "Gui/Controls/DataGrid.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/SplitView.hpp"
#include "Gui/Controls/TabControl.hpp"
#include "Gui/Controls/TextEditor.hpp"

namespace desktop {

// The table of one answer.
class DatabaseResultPane final : public gui::Panel {
 public:
  DatabaseResultPane(allocators::IAllocator& allocator, UniquePointer<database::IResultSet> result, uint64_t elapsed_ms);

  const database::IResultSet& result() const { return *result_; }
  gui::DataGrid& grid() { return grid_; }
  uint64_t elapsed_ms() const { return elapsed_ms_; }
  // The table as tab separated text / as CSV, the column names first. False if memory ran out.
  [[nodiscard]] bool to_text(String* out) const;
  [[nodiscard]] bool to_csv(String* out) const;

 private:
  // The rows are read from the result when the grid asks.
  class Model final : public gui::IGridModel {
   public:
    explicit Model(const database::IResultSet& result) : result_(result) {}
    uint32_t row_count() const override;
    bool cell_text(uint32_t row, uint32_t column, String* out) const override;

   private:
    const database::IResultSet& result_;
  };

  UniquePointer<database::IResultSet> result_;
  Model model_;
  gui::DataGrid grid_;
  uint64_t elapsed_ms_;
};

class DatabaseQueryPage final : public gui::Panel, public IPasswordWaiter {
 public:
  static constexpr uint32_t kMaxResults = 20;                    // tables kept of one run; the log says when there were more
  static constexpr uint32_t kStatementTimeoutMs = 60 * 60 * 1000;   // (there is a Stop command, so a long statement is left to run)
  static constexpr uint64_t kMaxLogBytes = 256 * 1024;

  DatabaseQueryPage(allocators::IAllocator& allocator, IDatabaseWorkspace& workspace, gui::ContextMenu* results_menu);
  ~DatabaseQueryPage();

  // --- The document
  gui::TextEditor& editor() { return editor_; }
  StringView path() const { return path_.view(); }
  StringView name() const { return name_.view(); }
  void set_document(StringView path, StringView name);
  bool modified() const { return editor_.modified() && !discarded_; }
  // The user chose "Don't Save" while the window was closing: the changes no longer count, unless the window stays after all.
  void set_discarded(bool discarded) { discarded_ = discarded; }
  bool blank() const { return path_.empty() && !editor_.modified() && editor_.text().empty() && !running(); }

  // --- Where it runs. Another connection or database ends the session with the one before.
  void bind(uint32_t source, StringView database);
  uint32_t source() const { return source_; }
  StringView database() const { return database_.view(); }

  // --- Running. All of these return at once.
  // The selected text if there is a selection, else the statement the caret is in / all of it. False if a run is under way or there is no connection.
  bool run_statement() { return start(Job::Statement); }
  bool run_script() { return start(Job::Script); }
  bool commit() { return start(Job::Commit); }
  bool roll_back() { return start(Job::Rollback); }
  void stop();
  // Ends the session (what is running is stopped first).
  void disconnect();
  bool running() const { return __atomic_load_n(&running_, __ATOMIC_ACQUIRE); }
  bool connected() const { return __atomic_load_n(&connected_, __ATOMIC_ACQUIRE); }
  bool in_transaction() const { return __atomic_load_n(&in_transaction_, __ATOMIC_ACQUIRE); }
  // Nothing is left to be done on its thread: it can be destroyed without waiting.
  bool idle() { return worker_.idle(); }

  // --- The answers
  gui::TabControl& results() { return results_; }
  gui::SplitView& split() { return split_; }
  gui::TextEditor& log() { return log_; }
  uint32_t result_count() const { return static_cast<uint32_t>(panes_.count()); }
  // The table that is shown (nullptr: none, or the messages are).
  DatabaseResultPane* shown_result();
  // What the status bar says while this query is the one in front.
  StringView status() const { return status_.view(); }
  StringView info() const { return info_.view(); }

  void password_answered(uint32_t source, bool given) override;

 private:
  enum class Job : uint8_t { None, Statement, Script, Commit, Rollback };

  bool start(Job job);
  static void on_work(void* self, gui::Control&);
  static void on_end_session(void* self, gui::Control&);
  static void on_result_chosen(void* self, gui::Control&);
  static void on_edited(void* self, gui::Control&);
  void work();
  void end_session();
  bool ensure_connected();
  void run_statements();
  void finish(StringView status);
  void clear_results();
  void update_info();
  void log_line(StringView text);
  void log_run(StringView statement);
  void say(StringView text);
  // For the worker, with the UI lock taken: is the page still part of a window? Once it was closed there is no lock any more, and what it shows is nobody's
  // concern: the worker then leaves the controls alone.
  bool on_screen() const { return window() != nullptr; }
  bool stopping() const { return __atomic_load_n(&stop_, __ATOMIC_ACQUIRE); }

  IDatabaseWorkspace& workspace_;
  gui::ContextMenu* results_menu_;
  gui::SplitView split_;
  gui::TextEditor editor_;
  gui::TabControl results_;
  gui::TextEditor log_;
  List<UniquePointer<DatabaseResultPane>> panes_;
  String path_, name_, status_, info_;
  bool discarded_ = false;
  uint32_t source_ = 0;
  String database_;

  // The run that is under way: set under the UI lock before the worker starts, its own after that.
  Job job_ = Job::None;
  String script_;
  uint64_t from_ = 0, to_ = 0, caret_ = 0;   // the part of it to run (to_ == 0: all), and where the caret was
  bool selection_ = false;
  bool running_ = false, stop_ = false, connected_ = false, in_transaction_ = false;   // (atomic)

  kernel::Mutex session_mutex_;   // guards the pointer, so that stop() never reaches a connection that is being taken down
  UniquePointer<database::IConnection> session_;
  HandlerThread worker_;          // (last: it ends first)
};

}  // namespace desktop
