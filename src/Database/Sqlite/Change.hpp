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

// INSERT, UPDATE and DELETE: the rows they are about, the constraints these have to keep, the indexes that follow them, and what triggers and foreign keys do then.
#pragma once
#include "Database/Sqlite/Engine.hpp"
#include "Database/Sqlite/Resolver.hpp"

namespace database::sqlite {

// "SET a = 1" or "SET (a, b) = (...)".
struct SetGroup {
  Expr* value = nullptr;
  Vec<int32_t> columns;          // of the table; kRowid
  uint32_t width = 1;
  uint32_t field = 0;            // (UPDATE ... FROM) where its values are in the rows that were gathered
};
struct SetPlan {
  Vec<SetGroup> groups;
  ArrayView<bool> changed;       // by column, generated ones too
  bool rowid = false;            // the rowid is set
  bool key = false;              // ... or the primary key of a table WITHOUT ROWID
  bool sets(int32_t column) const {
    for (const SetGroup& g : groups)
      for (int32_t c : g.columns)
        if (c == column) return true;
    return false;
  }
};

struct UpsertPlan {
  const Index* index = nullptr;
  bool rowid = false, any = false;
  bool nothing = false;
  SetPlan set;
  Expr* where = nullptr;
};

// An INSERT, UPDATE or DELETE (or a SELECT in a trigger) that can be run, as often as wanted.
struct ChangePlan {
  StatementKind kind = StatementKind::Select;
  const Table* table = nullptr;
  Conflict on_conflict = Conflict::Default;
  Select* select = nullptr;      // what to insert; or what finds the rows to change: their keys first
  SourceItem* target = nullptr;
  uint32_t keys = 0;             // how many columns of the SELECT are the key (the rowid, the primary key, or for a view all columns)
  bool gather = false;           // all rows have to be there before the first change
  bool everything = false;       // a DELETE without conditions
  // INSERT
  ArrayView<int32_t> fields;     // by column of the table: which value goes there; -1: its default
  int32_t rowid_field = -1;
  bool defaults = false;         // DEFAULT VALUES
  Vec<UpsertPlan*> upserts;
  int32_t excluded_cursor = -1;
  // UPDATE
  SetPlan set;
  bool from = false;
  bool ready = false;            // the foreign keys it touches make sense, and its triggers can be run
  // RETURNING
  Vec<ResultColumn> returning;
  bool has_returning = false;
  int32_t returning_cursor = -1;
};

// A row of a table outside of it.
struct RowImage {
  explicit RowImage(allocators::IAllocator& allocator) : values(allocator), source(allocator) {}
  List<Value> values;            // by column
  int64_t rowid = 0;
  Source source;                 // the same for expressions
  void show(const Table& table) {
    source.reset();
    source.set_table(&table);
    source.set_values(values.view());
    if (!table.without_rowid) source.set_rowid(rowid);
  }
};

// What finds a row again.
struct RowKey {
  explicit RowKey(allocators::IAllocator& allocator) : values(allocator) {}
  int64_t rowid = 0;
  List<Value> values;            // of the primary key, without a rowid
};

// The trees of a table that is being changed.
struct TableWriter {
  struct Entry {
    Entry(allocators::IAllocator& allocator, BTree& tree) : cursor(tree), values(allocator) {}
    const Index* index = nullptr;
    KeyInfo key;
    Cursor cursor;
    List<Value> values;          // the entry of the row that is being stored
    bool included = false;       // (a partial index has only some rows)
    bool needed = false;         // the entry is a new one
  };
  TableWriter(allocators::IAllocator& allocator, AttachedDatabase& db) : db(db), cursor(db.tree), entries(allocator), record(allocator) {}
  AttachedDatabase& db;
  const Table* table = nullptr;
  KeyInfo key;                   // of a table WITHOUT ROWID
  Cursor cursor;
  List<UniquePointer<Entry>> entries;
  ByteBuffer record;
  bool format4 = true;
  uint32_t busy = 0;             // in use further out: what is nested takes another one
};

// A trigger that can be run.
struct CompiledTrigger {
  explicit CompiledTrigger(allocators::IAllocator& allocator) : arena(allocator) {}
  const Trigger* trigger = nullptr;
  const Table* table = nullptr;
  Conflict on_conflict = Conflict::Default;   // of the statement around it, which its own statements take over
  Arena arena;
  Program program;
  int32_t new_cursor = -1, old_cursor = -1;
  Expr* when = nullptr;
  Vec<ChangePlan*> steps;
  uint32_t running = 0;
};

// A foreign key that points to a table, made ready to look for the rows that use a key.
struct ChildSearch {
  explicit ChildSearch(allocators::IAllocator& allocator) : arena(allocator) {}
  const ForeignKey* key = nullptr;
  Arena arena;
  Program program;
  Select* select = nullptr;      // the keys of the rows
  int32_t parent_cursor = -1;
  Vec<int32_t> parent_columns;   // of the parent, in the order of the key's
  SetPlan set;                   // what an action changes in the rows
};

class Changer {
 public:
  Changer(Engine& engine, Arena& arena, Program& program);
  // Runs a whole statement of the user's.
  [[nodiscard]] bool run_top(Statement* s, AnswerSink& sink);
  // Removes all rows of a table that is going to be dropped, as far as foreign keys are concerned.
  [[nodiscard]] bool empty_for_drop(const Table* table);
  // Stores one row as it is, without constraints (for ALTER TABLE and CREATE TABLE AS).
  [[nodiscard]] bool store_plain(const Table* table, RowImage& row);
  // Computes the generated columns of a row.
  [[nodiscard]] bool generate(const Table& table, RowImage& row);
  // Fills an index that is new (or emptied) from its table.
  [[nodiscard]] bool build_index(const Table* table, const Index* index);
  [[nodiscard]] bool entry_values(const Index& index, RowImage& row, List<Value>* out, bool* included);
  // Whether the parent of a row is there. *applies: the key has no NULL in it. The fault says when the key fits no table.
  struct ParentKey {
    const Table* table = nullptr;
    const Index* index = nullptr;   // nullptr: the rowid
    Vec<int32_t> order;             // for each column of the index: which column of the foreign key it is
  };
  [[nodiscard]] bool find_parent_key(const ForeignKey& key, ParentKey* out, bool* found);
  [[nodiscard]] bool search_parent_key(const ForeignKey& key, ParentKey* out, bool* found);
  [[nodiscard]] bool has_parent(const ForeignKey& key, const ParentKey& parent, const RowImage& row, bool* applies, bool* there);
  // Finds out what the names in a trigger mean, without running it. `watch` may be nullptr. *out: the trigger's statement, in `arena`.
  // (it may put values in columns that are not there: that is only an error when it runs)
  [[nodiscard]] bool examine_trigger(const Trigger* trigger, const Table* table, Arena& arena, NameWatch* watch, Statement** out);
  // A view as a table with the columns its SELECT gives.
  [[nodiscard]] bool describe_view(const Table* view, Resolver& resolver, const Table** out);
  // A row as it is now, at a cursor.
  [[nodiscard]] bool read_row(const Table& table, Cursor& cursor, RowImage* out);

 private:
  bool examining_ = false;
  enum class Outcome : uint8_t { Done, Skip, Update };   // Skip: the row stays as it was; Update: ON CONFLICT DO UPDATE
  struct Hit {
    explicit Hit(allocators::IAllocator& allocator) : key(allocator) {}
    const UpsertPlan* upsert = nullptr;
    RowKey key;
  };

  // --- Getting ready (ChangePlan.cpp)
  bool prepare(Statement* s, Resolver& resolver, Scope* outer, WithScope* with, Conflict from_outside, ChangePlan** out);
  bool prepare_insert(Statement* s, Resolver& resolver, Scope* outer, WithScope* with, ChangePlan* p);
  bool prepare_rows(Statement* s, Resolver& resolver, Scope* outer, WithScope* with, ChangePlan* p);
  bool prepare_set(const Vec<Assignment>& set, const Table& table, Resolver& resolver, Scope* scope, SetPlan* out);
  bool prepare_returning(Statement* s, Resolver& resolver, ChangePlan* p);
  bool check_target(const Table* table, TriggerEvent event);
  bool resolve_upsert(Upsert* u, uint32_t number, uint32_t count, const Table& table, Resolver& resolver, Scope* scope, UpsertPlan* out);
  bool resolve_trigger(Statement* s, Resolver& resolver, const Table* table, Conflict on_conflict, int32_t* new_cursor, int32_t* old_cursor, Vec<ChangePlan*>* steps);
  bool compile_trigger(const Trigger* trigger, const Table* table, Conflict on_conflict, CompiledTrigger** out);
  bool compile_search(const ForeignKey* key, const ParentKey& parent, ChildSearch** out);

  // --- Running
  bool run(ChangePlan& plan, Frame& frame);
  bool get_ready(ChangePlan& plan);
  bool run_insert(ChangePlan& plan, Frame& frame);
  bool insert_values(ChangePlan& plan, Frame& frame, ArrayView<const Value> values, RowImage& row);
  bool run_rows(ChangePlan& plan, Frame& frame);
  bool delete_everything(const Table& table);
  // Sets columns of the row with that key. `gathered`: the values are there already (UPDATE ... FROM).
  bool update_planned(ChangePlan& plan, Frame& frame, const SetPlan& set, const Expr* where, ArrayView<const Value> gathered, const RowKey& key, Conflict how);
  bool change_view_row(ChangePlan& plan, Frame& frame, ArrayView<const Value> values);
  bool set_values(const SetPlan& set, Frame& frame, ArrayView<const Value> gathered, RowImage& row, Value* rowid);
  bool give_returning(const ChangePlan& plan, Frame& frame, RowImage& row);

  // --- One row
  // What computes the new values of a row that is being changed. *go: false to leave it alone.
  class IFill {
   public:
    virtual bool fill(RowImage& old, RowImage& fresh, Value* rowid, bool* go) = 0;

   protected:
    ~IFill() = default;
  };
  bool insert_row(const Table& table, RowImage& row, Value* id, Conflict how, ChangePlan* plan, Frame* frame);
  bool update_row(const Table& table, const RowKey& key, const SetPlan& set, Conflict how, IFill& fill, ChangePlan* plan, Frame* frame);
  // `triggers`: those of the table run. `counts`: the row is one of those that changes() tells.
  bool delete_row(const Table& table, const RowKey& key, Conflict how, ChangePlan* plan, Frame* frame, bool triggers, bool counts);
  bool seek(const Table& table, Cursor& cursor, const RowKey& key, bool* found);
  bool copy_key(const Table& table, const RowImage& row, RowKey* out);
  bool same_key(const Table& table, const RowKey& a, const RowKey& b) const;
  bool to_rowid(Value& v, int64_t* out);
  bool adapt(const Table& table, RowImage& row);       // affinities
  bool check_types(const Table& table, const RowImage& row);
  bool check_row(TableWriter& writer, RowImage& row, const RowKey* old, const SetPlan* set, Conflict how, const ChangePlan* plan, Outcome* outcome, Hit* hit);
  bool check_unique(TableWriter& writer, RowImage& row, const RowKey* old, Conflict how, const ChangePlan* plan, Outcome* outcome, Hit* hit, bool* replaced);
  bool prepare_entries(TableWriter& writer, RowImage& row);
  bool store(TableWriter& writer, RowImage& row);
  // Takes the entries of a row out of the indexes; with `fresh` only those that will not be the same (whose entry is then not `needed`).
  bool remove_entries(TableWriter& writer, RowImage& old, bool fresh);
  bool remove_tree_row(TableWriter& writer, const RowKey& key);
  bool next_rowid(TableWriter& writer, int64_t* out);
  bool sequence_of(const Table& table, Engine::Sequence** out);
  bool write_sequences();
  template <class... Parts>
  bool violated(Conflict how, Code code, const Parts&... parts) {
    engine_.raised_ = how;
    return fault_.set(code, parts...);
  }
  bool unique_violated(Conflict how, const Table& table, const Index* index);
  bool writer_for(const Table& table, TableWriter** out);
  void count(bool counts);

  // --- Triggers
  bool has_triggers(const Table& table, TriggerEvent event);
  bool has_trigger(const Table& table, TriggerEvent event, TriggerTime time, const SetPlan* set);
  bool fires(const Trigger& trigger, const Table& table, TriggerEvent event, TriggerTime time, const SetPlan* set) const;
  // *skip: RAISE(IGNORE).
  bool fire(const Table& table, TriggerTime time, TriggerEvent event, const SetPlan* set, RowImage* old, RowImage* fresh, Conflict how, bool* skip);
  bool run_trigger(CompiledTrigger& trigger, RowImage* old, RowImage* fresh, bool* skip);

  // --- Foreign keys (ForeignKeys.cpp)
  bool keys_matter(const Table& table, const SetPlan* set);
  // Before the first row: are the parents there and do they have such a key?
  bool check_key_shapes(ChangePlan& plan);
  struct KnownParent {
    const ForeignKey* key = nullptr;
    ParentKey parent;
    bool found = false;
  };
  // Before a row goes (`old`), or before one is stored (`fresh`).
  bool check_keys(const Table& table, RowImage* old, RowImage* fresh, const SetPlan* set);
  bool act_on_children(const Table& table, RowImage& old, RowImage* fresh, const SetPlan* set);
  int64_t& violations_of(const ForeignKey& key);
  bool for_children(ChildSearch& search, RowImage& row, List<UniquePointer<RowKey>>* out);
  static bool parent_changed(const ParentKey& parent, const SetPlan& set);
  static bool may_replace(const Table& table, const SetPlan& set, Conflict how);
  static bool child_changed(const ForeignKey& key, const SetPlan& set);
  template <class Each>
  bool for_references(const Table& table, Each&& each);

  Engine& engine_;
  allocators::IAllocator& allocator_;
  Arena& arena_;
  Program& program_;
  Fault& fault_;
  Program no_program_;
  Frame plain_;                  // for the expressions of the schema
  List<UniquePointer<TableWriter>> writers_;
  List<UniquePointer<ChildSearch>> searches_;
  Vec<KnownParent> parents_;     // what find_parent_key() found
  UniquePointer<RowStore> answers_;   // of RETURNING
  List<ArrayView<Packed>> answer_rows_;
  uint32_t depth_ = 0;
  bool keys_only_ = false;       // (DROP TABLE) no triggers
};

}  // namespace database::sqlite
