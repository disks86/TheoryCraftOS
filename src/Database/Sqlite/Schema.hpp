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

// What a database holds: its tables, indexes, views and triggers, made from the CREATE statements in sqlite_schema. One Schema belongs to one connection and lives in
// an Arena; it is read again when another connection (or a rollback) has changed the original.
#pragma once
#include "Database/Sqlite/Ast.hpp"
#include "Database/Sqlite/Record.hpp"

namespace database::sqlite {

class Engine;
struct Table;

struct Column {
  StringView name;
  StringView type;               // as declared, "" for none
  Affinity affinity = Affinity::Blob;
  Collation collation = Collation::Binary;
  StringView collation_text;     // as it is written there
  StringView unknown_collation;  // the name of one that only the program knows that made the file
  bool not_null = false;
  Conflict not_null_conflict = Conflict::Default;
  bool unique = false;           // it says UNIQUE itself
  uint32_t primary = 0;          // its place in the primary key, from 1
  Expr* default_expr = nullptr;
  StringView default_text;
  Expr* generated = nullptr;     // a generated column
  bool stored = false;           // ... whose value is in the row
  bool hidden = false;           // an argument of a table-valued function
  int32_t position = -1;         // its field in the record; -1: none
  enum class Strict : uint8_t { None, Int, Integer, Real, Text, Blob, Any } strict = Strict::None;
  bool is_virtual() const { return generated && !stored; }
};

struct IndexColumn {
  int32_t column = -1;           // of the table; kRowid, or kExpression
  Expr* expr = nullptr;          // ... then this
  Collation collation = Collation::Binary;
  StringView collation_text;
  bool descending = false;
};
constexpr int32_t kRowid = -1, kExpression = -2;

struct Index {
  StringView name;
  Table* table = nullptr;
  uint32_t root = 0;
  bool unique = false;
  char origin = 'c';             // 'c': CREATE INDEX, 'u': UNIQUE, 'p': PRIMARY KEY
  Conflict on_conflict = Conflict::Default;
  Expr* where = nullptr;         // a partial index
  StringView where_text;
  StringView sql;                // "" for one that belongs to a constraint
  uint32_t key_columns = 0;      // how many of `columns` the index was declared with; the rest makes the entries differ (the rowid or primary key)
  Vec<IndexColumn> columns;
  ArrayView<KeyColumn> key;      // the same for the b-tree
  StringView unknown_collation;
  ArrayView<uint64_t> rows_per_key;   // from sqlite_stat1: how many rows have the same first n + 1 fields; [0] of the whole index is in `stat_rows`
  uint64_t stat_rows = 0;
  bool primary_tree = false;     // the tree of a table WITHOUT ROWID itself
  KeyInfo key_info(TextEncoding encoding) const { return KeyInfo{ArrayView<const KeyColumn>(key.data(), key.size()), encoding, primary_tree ? key_columns : uint64_t{0}}; }
};

struct Check {
  StringView name, text;
  Expr* expr = nullptr;
};

struct ForeignKey {
  Table* table = nullptr;        // the child
  Vec<int32_t> columns;
  StringView parent;
  Vec<StringView> parent_columns;   // empty: the parent's primary key
  ForeignKeyDef::Action on_delete = ForeignKeyDef::Action::NoAction, on_update = ForeignKeyDef::Action::NoAction;
  bool deferred = false;
};

struct Trigger {
  StringView name, table, sql;
  TriggerTime time = TriggerTime::Before;
  TriggerEvent event = TriggerEvent::Insert;
  Vec<Name> update_of;
  uint32_t database = 0;         // where it is kept
};

enum class Builtin : uint8_t { None, Schema, JsonEach, JsonTree, Pragma };

struct Table {
  StringView name;
  uint32_t database = 0;
  uint32_t root = 0;
  StringView sql;
  Vec<Column> columns;
  int32_t rowid_column = -1;     // the INTEGER PRIMARY KEY, which is the rowid
  Conflict rowid_conflict = Conflict::Default;
  bool without_rowid = false, strict = false, autoincrement = false;
  bool view = false, virtual_table = false;
  StringView module;             // of a virtual table
  Vec<Index*> indexes;           // newest first, those that replace on conflict last
  Index* primary = nullptr;      // of a table WITHOUT ROWID: its tree
  Vec<Check> checks;
  Vec<ForeignKey*> foreign_keys; // newest first
  uint32_t stored_columns = 0;   // fields in a record
  bool has_generated = false;
  uint64_t estimated_rows = 0;   // 0: not looked at yet
  uint64_t estimated_at = 0;     // the state of the database then; kAnalyzed: the number is from ANALYZE
  static constexpr uint64_t kAnalyzed = UINT64_MAX;
  Builtin builtin = Builtin::None;
  uint32_t builtin_id = 0;       // which pragma
  int32_t find_column(StringView name) const;
  bool is_system() const;
};

// A name for the rowid (when no column has it).
bool is_rowid_name(StringView name);

struct Schema {
  uint32_t database = 0;
  Vec<Table*> tables;
  Vec<Trigger*> triggers;
  Table* find_table(StringView name) const;
  Index* find_index(StringView name) const;
  Trigger* find_trigger(StringView name) const;
};

// What it takes to make the objects of a schema out of their statements.
struct SchemaContext {
  Engine& engine;
  Arena& arena;
  Fault& fault;
  uint32_t database;
  bool loading;                  // from a file: what is unknown (a function, a collation) is an error only when it is used
};
[[nodiscard]] bool build_table(const SchemaContext& context, const Statement& create, Table** out);
// `table` is not changed: add_index() puts the index there.
[[nodiscard]] bool build_index(const SchemaContext& context, const Statement& create, Table* table, Index** out);
[[nodiscard]] bool add_index(Arena& arena, Table* table, Index* index);
[[nodiscard]] bool build_trigger(const SchemaContext& context, const Statement& create, StringView sql, Trigger** out);
// Reads all of sqlite_schema.
[[nodiscard]] bool load_schema(const SchemaContext& context, Schema* out);

}  // namespace database::sqlite
