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

// One connection to SQLite databases: the main one, the temporary one and those that were attached; its transactions and settings; and the running of statements.
#pragma once
#include "Database/Sqlite/BTree.hpp"
#include "Database/Sqlite/Functions.hpp"
#include "Database/Sqlite/Run.hpp"
#include "Database/Sqlite/Schema.hpp"

namespace database::sqlite {

struct AttachedDatabase {
  AttachedDatabase(allocators::IAllocator& allocator, Fault& fault) : name(allocator), pager(allocator, fault), tree(allocator, pager, fault), arena(allocator) {}
  String name;
  Pager pager;
  BTree tree;
  Arena arena;                   // of the schema
  Schema schema;
  bool schema_loaded = false;
  bool schema_changed = false;   // in this transaction
  bool was_reading = false;      // before the statement
  bool schema_is_current = false;   // (during a commit)
  uint64_t schema_version = 0;   // the pager's, when it was read
  uint32_t schema_cookie = 0;
  uint32_t vacuum = 0;           // auto-vacuum for a database that is still empty, or after the next VACUUM when
  bool vacuum_chosen = false;    // ... somebody asked for it
  uint32_t page_size = 0;        // the same for the size of the pages (0: as it is)
  int64_t cache_size = -2000;    // pages, or KiB when negative
  uint64_t own_versions = 0;     // versions of the file that this connection made
  int32_t statement_savepoint = -1;
};

struct Settings {
  bool foreign_keys = false, recursive_triggers = false, case_sensitive_like = false, defer_foreign_keys = false, ignore_checks = false, writable_schema = false, query_only = false;
  int64_t busy_timeout_ms = 1000;
};

// What a column of an answer is.
struct AnswerColumn {
  StringView name;
  StringView type;               // as declared, or ""
  Affinity affinity = Affinity::None;
};
// Takes the answer of a statement.
class AnswerSink : public RowSink {
 public:
  // Before the first row (and also when there will be none).
  [[nodiscard]] virtual bool columns(ArrayView<const AnswerColumn> columns) = 0;

 protected:
  ~AnswerSink() = default;
};

// Says whether the statement that is running is to stop.
class ICancelSource {
 public:
  virtual bool cancel_wanted() const = 0;

 protected:
  ~ICancelSource() = default;
};

struct CompiledTrigger;
struct ChangePlan;

class Engine {
 public:
  Engine(allocators::IAllocator& allocator, FileRegistry& registry, filesystem::IFileSystem* files);
  ~Engine();
  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;

  // Opens the main database ("" or ":memory:": one in memory).
  [[nodiscard]] bool open(StringView path, bool create);
  void close();

  // Runs the next statement of `sql` from `*at` on and moves `*at` behind it. *done: there was none left.
  [[nodiscard]] bool run_next(StringView sql, uint64_t* at, uint32_t* variables, ArrayView<const Value> parameters, AnswerSink& sink, bool* done);
  // How many parameters all the statements in `sql` have.
  [[nodiscard]] bool count_parameters(StringView sql, uint32_t* out);

  allocators::IAllocator& allocator() { return allocator_; }
  Fault& fault() { return fault_; }
  StackLimit& stack() { return stack_; }
  Settings& settings() { return settings_; }
  ArrayView<const Value> parameters() const { return in_trigger() ? ArrayView<const Value>() : parameters_; }
  void set_cancel(const ICancelSource* source) { cancel_ = source; }
  bool cancelled() const { return cancel_ && cancel_->cancel_wanted(); }
  TextEncoding encoding() const { return encoding_; }
  // What the last statement was: "CREATE TABLE".
  const char* statement_kind() const { return kind_; }

  // --- Databases and what is in them
  [[nodiscard]] bool ensure_temporary();
  uint32_t database_count() const { return static_cast<uint32_t>(databases_.count()); }
  AttachedDatabase& database(uint32_t i) { return *databases_[i]; }
  bool has_database(uint32_t i) const { return i < databases_.count() && databases_[i]; }
  int32_t find_database(StringView name) const;
  [[nodiscard]] bool find_table(uint32_t database, StringView name, Table** out);
  // Looks in the temporary database, the main one and the others; or only in `home` (>= 0).
  [[nodiscard]] bool find_table_anywhere(StringView name, int32_t home, Table** out);
  double estimated_rows(const Table* table);
  [[nodiscard]] bool load_schemas();
  void forget_schema(uint32_t database) { databases_[database]->schema_loaded = false; }
  void mark_schema_changed(uint32_t database);

  // Reads the schemas outside of a statement. They can be looked at until end_look().
  [[nodiscard]] bool begin_look();
  void end_look();

  // --- Transactions
  bool in_transaction() const { return !autocommit_; }
  // Gets ready to change a database: from now on it can be, and the statement's changes to it can be undone.
  [[nodiscard]] bool start_writing(uint32_t database);
  [[nodiscard]] bool bump_cookie(uint32_t database);

  // --- Counters
  int64_t change_count() const { return mutations_; }   // another one whenever a row anywhere is
  int64_t total_changes() const { return total_changes_; }
  int64_t changes() const { return changes_; }
  int64_t last_rowid() const { return last_rowid_; }
  void set_last_rowid(int64_t id) { last_rowid_ = id; }
  int64_t seconds_now(int64_t* milliseconds);   // the time of the statement

  // --- Triggers
  bool in_trigger() const { return trigger_depth_ > 0; }
  bool raise(Conflict how, StringView message);
  // Set while an expression is computed that has to give the same each time ("a CHECK constraint", "an index", ...).
  const char* pure_use = nullptr;
  // "text" that names nothing is a text. ALTER TABLE turns that off to see whether something is missing.
  bool quoted_text = true;

  // --- PRAGMA (Pragma.cpp). What one used as a table looks like; false if there is none of that name.
  bool pragma_table(StringView name, Arena& arena, uint32_t* id, Vec<StringView>* columns, bool* argument) const;
  [[nodiscard]] bool run_pragma(Frame& frame, StringView name, StringView schema, bool has_schema, bool has_argument, StringView argument, AnswerSink& sink);
  // The rows of pragma_...(). `schema`: "" for any.
  [[nodiscard]] bool pragma_rows(uint32_t id, StringView schema, const Value* argument, RowSink& sink);

  // --- Used by the parts of the engine that carry out statements (Change*.cpp, Define*.cpp)
  friend class Changer;
  friend class Definer;
  friend class Checker;

 private:
  bool note_memory(bool ok);     // passes `ok` on; a failure for lack of memory is called that
  bool run_one(StringView sql, uint64_t* at, uint32_t* variables, ArrayView<const Value> parameters, AnswerSink& sink, bool* done);
  bool open_main(StringView path, bool create);
  bool look();
  struct SavepointName {
    explicit SavepointName(allocators::IAllocator& allocator) : name(allocator) {}
    String name;
    int64_t deferred = 0;        // violations at that time
    uint32_t schema_mask = 0;
  };
  // sqlite_sequence while a statement runs.
  struct Sequence {
    const Table* table;
    int64_t value;
    int64_t rowid;               // of the entry; 0: there is none yet
    bool dirty;
  };

  bool run_statement(Statement* s, AnswerSink& sink, Arena& arena, Program& program);
  bool run_once(Statement* s, AnswerSink& sink, Arena& arena, Program& program, bool* retry);
  bool run_control(Statement* s, AnswerSink& sink, bool* handled);
  bool run_select(Statement* s, AnswerSink& sink, Arena& arena, Program& program);
  bool begin_reading();
  bool ensure_schema(uint32_t database);
  bool finish_statement(bool ok);
  bool commit_all();
  void end_all();
  bool rollback_all();
  void stop_reading();
  bool open_savepoint_named(StringView name);
  int32_t find_savepoint(StringView name) const;
  bool rollback_to(uint32_t index);
  bool release(uint32_t index);
  // `database`: -1 for any. `argument`: nullptr for none.
  bool pragma_answer(uint32_t id, int32_t database, const StringView* argument, RowSink& sink);
  bool pragma_change(uint32_t id, int32_t database, StringView argument);
  bool describe_columns(int32_t database, StringView name, bool hidden, RowSink& sink);
  bool check_foreign_keys(int32_t database, const StringView* table, RowSink& sink);
  bool name_argument(const Expr* e, Frame& frame, Value* out);
  bool copy_database(uint32_t database, AttachedDatabase& to, bool into);
  bool attach(Statement* s, Frame& frame);
  bool detach(Statement* s, Frame& frame);
  bool vacuum(Statement* s, Frame& frame);
  bool wait_for_others(uint64_t started);

  NotingAllocator noting_;
  allocators::IAllocator& allocator_;   // (noting_)
  FileRegistry& registry_;
  filesystem::IFileSystem* files_;
  Fault fault_;
  StackLimit stack_;
  Settings settings_;
  TextEncoding encoding_ = TextEncoding::Utf8;
  List<UniquePointer<AttachedDatabase>> databases_;   // 0: main, 1: temp
  UniquePointer<AttachedDatabase> copy_;              // what VACUUM made, until it is committed
  ArrayView<const Value> parameters_;
  const ICancelSource* cancel_ = nullptr;
  const char* kind_ = "";

  bool autocommit_ = true;
  bool by_savepoint_ = false;    // the transaction was begun by a SAVEPOINT
  List<SavepointName> savepoints_;
  bool statement_running_ = false;
  Conflict raised_ = Conflict::Default;   // how far RAISE or a constraint undoes things

  int64_t total_changes_ = 0, changes_ = 0, statement_changes_ = 0, last_rowid_ = 0, mutations_ = 0;
  int64_t now_ms_ = 0;
  uint32_t trigger_depth_ = 0;
  int64_t violations_ = 0, deferred_violations_ = 0;   // of foreign keys: in this statement, in this transaction
  int64_t deferred_before_ = 0;                        // ... and when the statement began
  List<Sequence> sequences_;
  List<UniquePointer<CompiledTrigger>> triggers_;      // of the statement that is running
  String super_journal_;             // the file that ties the journals of a commit to several databases together, while it is there
};

// The schemas can be looked at while it lives.
class SchemaLook {
 public:
  explicit SchemaLook(Engine& engine) : engine_(engine), ok_(engine.begin_look()) {}
  ~SchemaLook() { engine_.end_look(); }
  SchemaLook(const SchemaLook&) = delete;
  SchemaLook& operator=(const SchemaLook&) = delete;
  bool ok() const { return ok_; }

 private:
  Engine& engine_;
  bool ok_;
};

// While it lives, functions that do not give the same each time are refused.
class PureUse {
 public:
  PureUse(Engine& engine, const char* what) : engine_(engine), before_(engine.pure_use) { engine.pure_use = what; }
  ~PureUse() { engine_.pure_use = before_; }
  PureUse(const PureUse&) = delete;
  PureUse& operator=(const PureUse&) = delete;

 private:
  Engine& engine_;
  const char* before_;
};

}  // namespace database::sqlite
