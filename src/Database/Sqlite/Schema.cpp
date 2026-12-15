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

#include "Database/Sqlite/Schema.hpp"
#include "Database/Sqlite/Engine.hpp"
#include "Database/Sqlite/Parser.hpp"
#include "Database/Sqlite/Resolver.hpp"

namespace database::sqlite {

bool is_rowid_name(StringView name) { return same_name(name, "rowid") || same_name(name, "_rowid_") || same_name(name, "oid"); }

int32_t Table::find_column(StringView wanted) const {
  for (uint32_t i = 0; i < columns.count(); ++i)
    if (same_name(columns[i].name, wanted)) return static_cast<int32_t>(i);
  return -1;
}

bool Table::is_system() const { return name.size() >= 7 && same_name(name.first(7), "sqlite_"); }

Table* Schema::find_table(StringView name) const {
  for (Table* t : tables)
    if (same_name(t->name, name)) return t;
  return nullptr;
}

Index* Schema::find_index(StringView name) const {
  for (Table* t : tables)
    for (Index* i : t->indexes)
      if (same_name(i->name, name)) return i;
  return nullptr;
}

Trigger* Schema::find_trigger(StringView name) const {
  for (Trigger* t : triggers)
    if (same_name(t->name, name)) return t;
  return nullptr;
}

namespace {
constexpr const char* kStandardTypes[] = {"ANY", "BLOB", "INT", "INTEGER", "REAL", "TEXT"};

bool make_key(Arena& arena, Index* index) {
  index->key = arena.make_array<KeyColumn>(index->columns.count());
  if (index->key.size() != index->columns.count()) [[unlikely]] return false;
  for (uint32_t i = 0; i < index->columns.count(); ++i) index->key[i] = KeyColumn{index->columns[i].collation, index->columns[i].descending};
  return true;
}

// Takes the columns an index is declared with, which may be expressions.
bool add_key_columns(const SchemaContext& context, Table* table, const Vec<IndexedColumn>& from, bool constraint, Index* index) {
  for (const IndexedColumn& c : from) {
    IndexColumn column;
    column.descending = c.descending;
    Expr* e = c.expr;
    StringView collation;
    while (e->op == Op::Collate) {
      if (collation.empty()) collation = e->name.text;
      e = e->left;
    }
    // ('b' in quotes is taken for a name here)
    if (e->op == Op::String) {
      e->op = Op::Name;
      e->name = Name{e->text, e->span};
    }
    if (!resolve_schema_expression(context, table, e, constraint ? SelfUse::Constraint : SelfUse::Index, index->name)) return false;
    if (e->op == Op::Column) {
      column.column = e->column;
      column.collation = e->column >= 0 ? table->columns[e->column].collation : Collation::Binary;
      if (e->column >= 0) column.collation_text = table->columns[e->column].collation_text;
      if (e->column >= 0 && collation.empty() && !table->columns[e->column].unknown_collation.empty()) index->unknown_collation = table->columns[e->column].unknown_collation;
    } else {
      if (constraint) return context.fault.set(Code::Error, "expressions prohibited in PRIMARY KEY and UNIQUE constraints");
      column.column = kExpression;
      column.expr = e;
      column.collation = expression_collation(e);
    }
    if (!collation.empty() && !find_collation(collation, &column.collation)) {
      if (!context.loading) return context.fault.set(Code::Error, "no such collation sequence: ", collation);
      index->unknown_collation = collation;
    }
    if (!collation.empty()) column.collation_text = collation;
    if (!index->columns.push(context.arena, column)) [[unlikely]] return false;
  }
  index->key_columns = index->columns.count();
  return true;
}

// Every entry of an index ends with what finds the row: the rowid, or the columns of the primary key that are not in it yet.
bool finish_index(Arena& arena, Table* table, Index* index) {
  if (!table->without_rowid) {
    if (!index->columns.push(arena, IndexColumn())) [[unlikely]] return false;
  } else if (table->primary && table->primary != index) {
    for (uint32_t i = 0; i < table->primary->key_columns; ++i) {
      const IndexColumn& c = table->primary->columns[i];
      bool there = false;
      for (const IndexColumn& have : index->columns) there |= have.column == c.column && have.collation == c.collation;
      IndexColumn added = c;
      added.descending = c.descending && index->origin == 'c';   // (SQLite forgets it in the indexes of the CREATE TABLE statement)
      if (!there && !index->columns.push(arena, added)) [[unlikely]] return false;
    }
  }
  return make_key(arena, index);
}

bool is_word(StringView text, const char* word) { return same_name(text, StringView(word)); }

Column::Strict strict_type(StringView type) {
  struct Known {
    const char* name;
    Column::Strict type;
  };
  static constexpr Known kTypes[] = {{"INT", Column::Strict::Int}, {"INTEGER", Column::Strict::Integer}, {"REAL", Column::Strict::Real},
                                     {"TEXT", Column::Strict::Text}, {"BLOB", Column::Strict::Blob}, {"ANY", Column::Strict::Any}};
  for (const Known& k : kTypes)
    if (is_word(type, k.name)) return k.type;
  return Column::Strict::None;
}

bool is_constant(Expr* e) {
  bool constant = true;
  walk(e, [&](Expr* x) {
    if (x->op == Op::Column || x->op == Op::Subquery || x->op == Op::Exists || (x->op == Op::In && x->select) || x->op == Op::Variable) constant = false;
    return true;
  });
  return constant;
}

}  // namespace

bool add_index(Arena& arena, Table* table, Index* index) {
  Vec<Index*> in_order;
  if (!in_order.push(arena, index)) [[unlikely]] return false;
  for (Index* i : table->indexes)
    if (!in_order.push(arena, i)) [[unlikely]] return false;
  Vec<Index*> all;
  for (Index* i : in_order)
    if (i->on_conflict != Conflict::Replace && !all.push(arena, i)) [[unlikely]] return false;
  for (Index* i : in_order)
    if (i->on_conflict == Conflict::Replace && !all.push(arena, i)) [[unlikely]] return false;
  table->indexes = all;
  return true;
}

bool build_table(const SchemaContext& context, const Statement& create, Table** out) {
  Arena& arena = context.arena;
  Fault& fault = context.fault;
  const TableDef& def = *create.definition;
  Table* t = arena.make<Table>();
  if (!t) [[unlikely]] return false;
  t->name = create.name.text;
  t->database = context.database;
  t->strict = def.strict;
  uint32_t plain = 0;
  if (def.columns.count() > 2000) return fault.set(Code::Error, "too many columns on ", t->name);
  for (const ColumnDef& c : def.columns) {
    Column column;
    column.name = c.name.text;
    column.type = c.type;
    column.unique = c.unique;
    for (const char* standard : kStandardTypes)   // (shown in capitals, as SQLite does)
      if (same_name(c.type, standard)) column.type = standard;
    if (t->find_column(column.name) >= 0) return fault.set(Code::Error, "duplicate column name: ", column.name);
    column.affinity = c.type.empty() ? Affinity::Blob : affinity_of_type(c.type);
    column.not_null = c.not_null;
    column.not_null_conflict = c.not_null_conflict;
    column.collation_text = c.collation.text;
    if (!c.collation.empty() && !find_collation(c.collation.text, &column.collation)) {
      if (!context.loading) return fault.set(Code::Error, "no such collation sequence: ", c.collation.text);
      column.unknown_collation = c.collation.text;
    }
    if (c.generated && c.default_expr) return fault.set(Code::Error, "cannot use DEFAULT on a generated column");
    if (c.default_expr) {
      if (c.default_expr->op == Op::Name && c.default_expr->quoted) {   // a word: its text
        c.default_expr->op = Op::String;
        c.default_expr->text = c.default_expr->name.text;
      } else if (c.default_expr->op == Op::Name && (same_name(c.default_expr->name.text, "true") || same_name(c.default_expr->name.text, "false"))) {
        c.default_expr->op = Op::Integer;
        c.default_expr->integer = same_name(c.default_expr->name.text, "true");
      }
      Fault ignored(arena.allocator());
      const SchemaContext quiet{context.engine, arena, ignored, context.database, context.loading};
      // (it may not look at the row, so there is none to look at)
      Table none;
      if (!resolve_schema_expression(quiet, &none, c.default_expr, SelfUse::Default, StringView()) || !is_constant(c.default_expr)) {
        if (ignored.any() && !ignored.message().starts_with("no such column") && primary_code(ignored.code()) != Code::NoMem && !ignored.message().contains("prohibited"))
          return fault.set(ignored.code(), ignored.message());
        return fault.set(Code::Error, "default value of column [", column.name, "] is not constant");
      }
      column.default_expr = c.default_expr;
      column.default_text = c.default_text;
    }
    column.generated = c.generated;
    column.stored = c.stored;
    t->has_generated |= c.generated != nullptr;
    plain += c.generated == nullptr;
    if (def.strict) {
      if (c.type.empty()) return fault.set(Code::Error, "missing datatype for ", t->name, ".", column.name);
      column.strict = strict_type(c.type);
      if (column.strict == Column::Strict::None) return fault.set(Code::Error, "unknown datatype for ", t->name, ".", column.name, ": \"", c.type, "\"");
      if (column.strict == Column::Strict::Any) column.affinity = Affinity::Blob;
    }
    if (!t->columns.push(arena, column)) [[unlikely]] return false;
  }
  if (plain == 0) return fault.set(Code::Error, "must have at least one non-generated column");

  // The keys, in the order they are written: each makes an index, unless an INTEGER PRIMARY KEY makes the column the rowid.
  bool primary_seen = false, autoincrement = def.autoincrement;
  for (const ColumnDef& c : def.columns) autoincrement |= c.autoincrement;
  // (that of a table WITHOUT ROWID is made after the others when it is an INTEGER PRIMARY KEY, since SQLite sees that too late)
  const KeyDef* late = nullptr;
  for (uint32_t n = 0; n <= def.keys.count(); ++n) {
    if (n == def.keys.count() && !late) break;
    const bool is_late = n == def.keys.count();
    const KeyDef& key = is_late ? *late : def.keys[n];
    if (key.primary && !is_late) {
      if (primary_seen) return fault.set(Code::Error, "table \"", t->name, "\" has more than one primary key");
      primary_seen = true;
      const IndexedColumn& only = key.columns[0];
      const Expr* name = only.expr;
      while (name->op == Op::Collate) name = name->left;
      for (const IndexedColumn& c : key.columns) {
        const Expr* e = c.expr;
        while (e->op == Op::Collate) e = e->left;
        const int32_t at = e->op == Op::Name ? t->find_column(e->name.text) : e->op == Op::String ? t->find_column(e->text) : -1;
        if (at < 0) continue;
        if (t->columns[at].generated) return fault.set(Code::Error, "generated columns cannot be part of the PRIMARY KEY");
        if (t->columns[at].primary == 0) t->columns[at].primary = static_cast<uint32_t>(&c - key.columns.begin()) + 1;
      }
      bool of_column = false;   // (a descending key only counts when it is written with the column: an old slip of SQLite's that files depend on)
      for (const ColumnDef& c : def.columns) of_column |= c.primary_key;
      const int32_t at = key.columns.count() == 1 && name->op == Op::Name ? t->find_column(name->name.text) : -1;
      if (at >= 0 && is_word(t->columns[at].type, "INTEGER") && !(of_column && only.descending)) {
        if (!def.without_rowid) {
          t->rowid_column = at;
          t->rowid_conflict = key.on_conflict;
          t->autoincrement = autoincrement;
          continue;
        }
        late = &key;
      }
      if (autoincrement) return fault.set(Code::Error, def.without_rowid ? "AUTOINCREMENT not allowed on WITHOUT ROWID tables" : "AUTOINCREMENT is only allowed on an INTEGER PRIMARY KEY");
      if (late) continue;
    }
    Index* index = arena.make<Index>();
    if (!index) [[unlikely]] return false;
    index->table = t;
    index->unique = true;
    index->origin = key.primary ? 'p' : 'u';
    index->on_conflict = key.on_conflict == Conflict::Default ? Conflict::Abort : key.on_conflict;
    if (!add_key_columns(context, t, key.columns, true, index)) return false;
    const bool conflict_given = key.on_conflict != Conflict::Default;
    Index* same = nullptr;
    for (Index* have : t->indexes) {
      bool equal = have->key_columns == index->key_columns;
      for (uint32_t i = 0; equal && i < index->key_columns; ++i)
        equal = have->columns[i].column == index->columns[i].column && have->columns[i].collation == index->columns[i].collation;
      if (equal) same = have;
    }
    if (same) {
      // (stat_rows says here whether the constraint came with an ON CONFLICT)
      if (conflict_given && same->stat_rows && same->on_conflict != index->on_conflict) return fault.set(Code::Error, "conflicting ON CONFLICT clauses specified");
      if (conflict_given && !same->stat_rows) {
        same->on_conflict = index->on_conflict;
        same->stat_rows = 1;
      }
      if (key.primary) same->origin = 'p';
      continue;
    }
    index->stat_rows = conflict_given;
    String name(arena.allocator());
    if (!name.append("sqlite_autoindex_") || !name.append(t->name) || !name.push_back('_') || !name.append_uint(t->indexes.count() + 1) || !arena.copy(name.view(), &index->name))
      [[unlikely]] return false;
    if (!add_index(arena, t, index)) [[unlikely]] return false;
  }
  for (Index* i : t->indexes) i->stat_rows = 0;
  if (autoincrement && !t->autoincrement) return fault.set(Code::Error, "AUTOINCREMENT is only allowed on an INTEGER PRIMARY KEY");

  if (def.without_rowid) {
    if (!primary_seen) return fault.set(Code::Error, "PRIMARY KEY missing on table ", t->name);
    t->without_rowid = true;
    for (Index* i : t->indexes)
      if (i->origin == 'p') t->primary = i;
    Index* p = t->primary;
    if (!p) return fault.corrupt();
    p->primary_tree = true;
    // Each column counts once.
    for (uint32_t i = 1; i < p->columns.count();) {
      bool twice = false;
      for (uint32_t k = 0; k < i; ++k) twice |= p->columns[k].column == p->columns[i].column && p->columns[k].collation == p->columns[i].collation;
      if (twice) p->columns.remove_at(i);
      else ++i;
    }
    p->key_columns = p->columns.count();
    for (uint32_t i = 0; i < p->key_columns; ++i) {
      Column& c = t->columns[p->columns[i].column];
      if (!c.not_null) {
        c.not_null = true;
        c.not_null_conflict = Conflict::Abort;
      }
      if (c.position < 0) c.position = static_cast<int32_t>(i);
    }
    uint32_t position = p->key_columns;
    for (uint32_t i = 0; i < t->columns.count(); ++i) {
      Column& c = t->columns[i];
      if (c.position >= 0 || c.is_virtual()) continue;
      c.position = static_cast<int32_t>(position++);
      IndexColumn rest;
      rest.column = static_cast<int32_t>(i);
      rest.collation = c.collation;   // (its name is not kept: SQLite shows BINARY for these)
      if (!p->columns.push(arena, rest)) [[unlikely]] return false;
    }
    t->stored_columns = position;
  } else {
    uint32_t position = 0;
    for (Column& c : t->columns)
      if (!c.is_virtual()) c.position = static_cast<int32_t>(position++);
    t->stored_columns = position;
  }
  for (Index* i : t->indexes)
    if (!finish_index(arena, t, i)) return false;

  for (Column& c : t->columns)
    if (c.generated && !resolve_schema_expression(context, t, c.generated, SelfUse::Generated, c.name)) return false;
  for (const CheckDef& c : def.checks) {
    Check check{c.name.text, c.text, c.expr};
    if (!resolve_schema_expression(context, t, check.expr, SelfUse::Check, StringView()) || !t->checks.push(arena, check)) return false;
  }
  for (uint32_t k = def.foreign_keys.count(); k-- > 0;) {
    const ForeignKeyDef& f = def.foreign_keys[k];
    ForeignKey* key = arena.make<ForeignKey>();
    if (!key) [[unlikely]] return false;
    key->table = t;
    key->parent = f.parent.text;
    key->on_delete = f.on_delete;
    key->on_update = f.on_update;
    key->deferred = f.deferred;
    for (const Name& n : f.columns) {
      const int32_t at = t->find_column(n.text);
      if (at < 0) return fault.set(Code::Error, "unknown column \"", n.text, "\" in foreign key definition");
      if (!key->columns.push(arena, at)) [[unlikely]] return false;
    }
    for (const Name& n : f.parent_columns)
      if (!key->parent_columns.push(arena, n.text)) [[unlikely]] return false;
    if (f.parent_columns.count() && f.parent_columns.count() != f.columns.count()) {
      if (f.columns.count() == 1) return fault.set(Code::Error, "foreign key on ", f.columns[0].text, " should reference only one column of table ", f.parent.text);
      return fault.set(Code::Error, "number of columns in foreign key does not match the number of columns in the referenced table");
    }
    if (!t->foreign_keys.push(arena, key)) [[unlikely]] return false;
  }
  *out = t;
  return true;
}

bool build_index(const SchemaContext& context, const Statement& create, Table* table, Index** out) {
  Index* index = context.arena.make<Index>();
  if (!index) [[unlikely]] return false;
  index->table = table;
  index->name = create.name.text;
  index->unique = create.unique;
  index->on_conflict = create.unique ? Conflict::Abort : Conflict::Default;
  if (!add_key_columns(context, table, create.indexed, false, index)) return false;
  if (create.index_where) {
    index->where = create.index_where;
    index->where_text = create.index_where_text;
    if (!resolve_schema_expression(context, table, index->where, SelfUse::PartialIndex, StringView())) return false;
  }
  if (!finish_index(context.arena, table, index)) return false;
  *out = index;
  return true;
}

bool build_trigger(const SchemaContext& context, const Statement& create, StringView sql, Trigger** out) {
  Trigger* t = context.arena.make<Trigger>();
  if (!t) [[unlikely]] return false;
  t->name = create.name.text;
  t->table = create.table.text;
  t->sql = sql;
  t->time = create.time;
  t->event = create.event;
  t->update_of = create.update_of;
  t->database = context.database;
  *out = t;
  return true;
}

namespace {

struct Row {
  StringView type, name, table, sql;
  uint32_t root = 0;
};

bool malformed(const SchemaContext& context, StringView name, StringView why) {
  if (context.fault.any() && primary_code(context.fault.code()) != Code::Error) return false;
  String reason(context.arena.allocator());
  (void)reason.append(context.fault.any() ? context.fault.message() : why);
  context.fault.clear();
  if (reason.empty()) return context.fault.set(Code::Corrupt, "malformed database schema (", name.empty() ? StringView("?") : name, ")");
  return context.fault.set(Code::Corrupt, "malformed database schema (", name.empty() ? StringView("?") : name, ") - ", reason.view());
}

// The table sqlite_schema itself, which no statement makes.
Table* make_schema_table(const SchemaContext& context) {
  Table* t = context.arena.make<Table>();
  if (!t) [[unlikely]] return nullptr;
  t->name = context.database == 1 ? "sqlite_temp_schema" : "sqlite_schema";
  t->database = context.database;
  t->root = 1;
  t->builtin = Builtin::Schema;
  static constexpr const char* kNames[5] = {"type", "name", "tbl_name", "rootpage", "sql"};
  for (const char* name : kNames) {
    Column c;
    c.name = name;
    c.type = same_name(c.name, "rootpage") ? "INT" : "TEXT";
    c.affinity = affinity_of_type(c.type);
    c.position = static_cast<int32_t>(t->stored_columns++);
    if (!t->columns.push(context.arena, c)) [[unlikely]] return nullptr;
  }
  return t;
}

bool load_table(const SchemaContext& context, Schema* out, const Row& row) {
  Parser parser(context.arena, context.fault, context.engine.stack(), row.sql);
  Statement* s = nullptr;
  if (!parser.parse_statement(&s)) return malformed(context, row.name, "");
  if (!s) return malformed(context, row.name, "");
  Table* t = nullptr;
  if (s->kind == StatementKind::CreateTable && s->definition) {
    if (!build_table(context, *s, &t)) return malformed(context, row.name, "");
    if (row.root < 2) return malformed(context, row.name, "invalid rootpage");
    t->root = row.root;
    if (t->primary) t->primary->root = row.root;
  } else if (s->kind == StatementKind::CreateView || s->kind == StatementKind::CreateVirtual) {
    t = context.arena.make<Table>();
    if (!t) [[unlikely]] return false;
    t->view = s->kind == StatementKind::CreateView;
    t->virtual_table = !t->view;
    t->module = s->module.text;
  } else {
    return malformed(context, row.name, "");
  }
  t->name = row.name;
  t->database = context.database;
  t->sql = row.sql;
  return out->tables.push(context.arena, t);
}

bool load_index(const SchemaContext& context, Schema* out, const Row& row) {
  if (row.sql.empty()) {
    // The index of a constraint: the table has made it already.
    Index* index = out->find_index(row.name);
    if (!index || !same_name(index->table->name, row.table)) return malformed(context, row.name, "orphan index");
    if (row.root < 2 && !index->primary_tree) return malformed(context, row.name, "invalid rootpage");
    if (!index->primary_tree) index->root = row.root;
    return true;
  }
  Parser parser(context.arena, context.fault, context.engine.stack(), row.sql);
  Statement* s = nullptr;
  if (!parser.parse_statement(&s) || !s || s->kind != StatementKind::CreateIndex) return malformed(context, row.name, "");
  Table* table = out->find_table(s->table.text);
  if (!table || table->view || table->virtual_table) return malformed(context, row.name, "orphan index");
  Index* index = nullptr;
  if (!build_index(context, *s, table, &index)) return malformed(context, row.name, "");
  if (row.root < 2) return malformed(context, row.name, "invalid rootpage");
  index->root = row.root;
  index->name = row.name;
  index->sql = row.sql;
  return add_index(context.arena, table, index);
}

}  // namespace

bool load_schema(const SchemaContext& context, Schema* out) {
  out->database = context.database;
  Table* own = make_schema_table(context);
  if (!own || !out->tables.push(context.arena, own)) [[unlikely]] return false;
  BTree& tree = context.engine.database(context.database).tree;
  if (tree.pager().page_count() == 0) return true;
  Vec<Row> rows;
  {
    Cursor cursor(tree);
    cursor.open(1, nullptr);
    if (!cursor.first()) return false;
    while (cursor.valid()) {
      Row row;
      Value v;
      bool present;
      StringView* const texts[5] = {&row.type, &row.name, &row.table, nullptr, &row.sql};
      for (uint32_t i = 0; i < 5; ++i) {
        if (!cursor.field(i, false, &v, &present)) return false;
        if (i == 3) row.root = static_cast<uint32_t>(value_integer(v));
        else if (v.is_text() && !context.arena.copy(v.text(), texts[i])) [[unlikely]] return false;
      }
      if (!rows.push(context.arena, row)) [[unlikely]] return false;
      if (!cursor.next()) return false;
    }
  }
  for (const Row& row : rows) {
    if (!same_name(row.type, "table") && !same_name(row.type, "view")) continue;
    if (row.sql.empty()) return malformed(context, row.name, "");
    if (!load_table(context, out, row)) return false;
  }
  for (const Row& row : rows)
    if (same_name(row.type, "index") && !load_index(context, out, row)) return false;
  for (const Row& row : rows) {
    if (!same_name(row.type, "trigger")) continue;
    Parser parser(context.arena, context.fault, context.engine.stack(), row.sql);
    Statement* s = nullptr;
    Trigger* t = nullptr;
    if (!parser.parse_statement(&s) || !s || s->kind != StatementKind::CreateTrigger) return malformed(context, row.name, "");
    if (!build_trigger(context, *s, row.sql, &t)) return false;
    t->name = row.name;
    if (!out->triggers.push(context.arena, t)) [[unlikely]] return false;
  }
  for (const Table* t : out->tables)
    for (const Index* i : t->indexes)
      if (i->root == 0) return malformed(context, i->name, "orphan index");

  // sqlite_stat1: how many rows share a key.
  if (const Table* stat = out->find_table("sqlite_stat1"); stat && stat->columns.count() >= 3 && !stat->view && !stat->virtual_table && !stat->without_rowid) {
    Cursor cursor(tree);
    cursor.open(stat->root, nullptr);
    if (!cursor.first()) return false;
    while (cursor.valid()) {
      Value table, index, text;
      bool present;
      if (!cursor.field(0, false, &table, &present) || !cursor.field(1, false, &index, &present) || !cursor.field(2, false, &text, &present)) return false;
      Table* t = table.is_text() ? out->find_table(table.text()) : nullptr;
      Index* i = nullptr;
      if (t && index.is_text())
        for (Index* x : t->indexes)
          if (same_name(x->name, index.text()) || (x->primary_tree && same_name(index.text(), t->name))) i = x;
      if (t && text.is_text()) {
        const uint64_t fields = i ? i->key_columns : 0;
        if (i && !i->rows_per_key.size()) i->rows_per_key = context.arena.make_array<uint64_t>(fields);
        uint64_t n = 0, number = 0;
        bool digits = false;
        for (uint64_t k = 0; k <= text.text().size(); ++k) {
          const char c = k < text.text().size() ? text.text()[k] : ' ';
          if (is_digit(c)) {
            number = number < (uint64_t{1} << 50) ? number * 10 + static_cast<uint64_t>(c - '0') : number;
            digits = true;
          } else if (c == ' ' && digits) {
            if (n == 0) {
              t->estimated_rows = number ? number : 1;
              t->estimated_at = Table::kAnalyzed;
            }
            if (n == 0 && i) i->stat_rows = number;
            if (n > 0 && i && n - 1 < i->rows_per_key.size()) i->rows_per_key[n - 1] = number ? number : 1;
            ++n;
            number = 0;
            digits = false;
          } else if (c != ' ') {
            break;   // "unordered", "sz=...": hints this does not use
          }
        }
        if (i && n <= fields) i->rows_per_key = ArrayView<uint64_t>();
      }
      if (!cursor.next()) return false;
    }
  }
  return true;
}

}  // namespace database::sqlite
