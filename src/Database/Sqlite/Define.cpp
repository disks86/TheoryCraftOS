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

#include "Database/Sqlite/Define.hpp"
#include "Database/Sqlite/Parser.hpp"
#include "Database/Sqlite/Sort.hpp"

namespace database::sqlite {

bool Definer::run(Statement* s) {
  switch (s->kind) {
    case StatementKind::CreateTable: return create_table(s);
    case StatementKind::CreateIndex: return create_index(s);
    case StatementKind::CreateView: return create_view(s);
    case StatementKind::CreateTrigger: return create_trigger(s);
    case StatementKind::CreateVirtual: return fault_.set(Code::Error, "no such module: ", s->module.text);
    case StatementKind::DropTable: case StatementKind::DropView: return drop_table(s);
    case StatementKind::DropIndex: return drop_index(s);
    case StatementKind::DropTrigger: return drop_trigger(s);
    case StatementKind::RenameTable: return rename_table(s);
    case StatementKind::AddColumn: return add_column(s);
    case StatementKind::RenameColumn: return rename_column(s);
    case StatementKind::DropColumn: return drop_column(s);
    case StatementKind::Reindex: return reindex(s);
    case StatementKind::Analyze: return analyze(s);
    default: return fault_.set(Code::Error, "not a statement that can be run");
  }
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Names

bool Definer::database_of(const Name& schema, uint32_t* out) {
  const int32_t db = engine_.find_database(schema.text);
  if (db < 0) return fault_.set(Code::Error, "unknown database ", schema.text);
  if (db == 1 && !engine_.ensure_temporary()) return false;
  *out = static_cast<uint32_t>(db);
  return true;
}

bool Definer::target_database(Statement* s, uint32_t* out) {
  *out = 0;
  if (!s->schema.empty()) {
    if (s->temp && !same_name(s->schema.text, "temp")) return fault_.set(Code::Error, "temporary table name must be unqualified");
    return database_of(s->schema, out);
  }
  if (!s->temp) return true;
  *out = 1;
  return engine_.ensure_temporary();
}

bool Definer::check_name(StringView name) {
  if (!engine_.settings().writable_schema && name.size() >= 7 && same_name(name.first(7), "sqlite_")) return fault_.set(Code::Error, "object name reserved for internal use: ", name);
  return true;
}

bool Definer::make_text(StringView* out, const char* before, StringView text) {
  String s(allocator_);
  return s.append(before) && s.append(text) && arena_.copy(s.view(), out);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// sqlite_schema

bool Definer::add_entry(uint32_t database, const char* type, StringView name, StringView table, uint32_t root, StringView sql) {
  RowImage row(allocator_);
  if (!row.values.resize(5)) [[unlikely]] return false;
  row.values[0].borrow(ValueType::Text, type);
  row.values[1].borrow(ValueType::Text, name);
  row.values[2].borrow(ValueType::Text, table);
  row.values[3].set_integer(root);
  if (!sql.empty()) row.values[4].borrow(ValueType::Text, sql);
  AttachedDatabase& db = engine_.database(database);
  ByteBuffer record(allocator_);
  uint32_t format;
  if (!db.tree.get_meta(Meta::SchemaFormat, &format) || !encode_record(row.values.view(), db.tree.encoding(), format >= 4, ArrayView<const bool>(), &record)) return false;
  Cursor cursor(db.tree);
  cursor.open(1, nullptr);
  int64_t last = 0;
  if (!cursor.last() || (cursor.valid() && !cursor.rowid(&last))) return false;
  if (last == INT64_MAX) [[unlikely]] return fault_.set(Code::Full);
  return db.tree.insert_row(cursor, last + 1, record.view());
}

bool Definer::read_entries(uint32_t database, Vec<Entry>* out) {
  *out = Vec<Entry>();
  AttachedDatabase& db = engine_.database(database);
  if (db.pager.page_count() == 0) return true;
  Cursor cursor(db.tree);
  cursor.open(1, nullptr);
  if (!cursor.first()) return false;
  while (cursor.valid()) {
    Entry e;
    StringView* const texts[5] = {&e.type, &e.name, &e.table, nullptr, &e.sql};
    if (!cursor.rowid(&e.rowid)) return false;
    for (uint32_t i = 0; i < 5; ++i) {
      Value v;
      bool present;
      if (!cursor.field(i, false, &v, &present)) return false;
      if (i == 3) e.root = value_integer(v);
      else if (v.is_text() && !arena_.copy(v.text(), texts[i])) [[unlikely]] return false;
      if (i == 4) e.has_sql = v.is_text();
    }
    if (!out->push(arena_, e) || !cursor.next()) return false;
  }
  return true;
}

// Stores the entries that were changed and takes out those that were removed.
bool Definer::write_entries(uint32_t database, const Vec<Entry>& entries) {
  AttachedDatabase& db = engine_.database(database);
  uint32_t format;
  if (!db.tree.get_meta(Meta::SchemaFormat, &format)) return false;
  Cursor cursor(db.tree);
  cursor.open(1, nullptr);
  for (const Entry& e : entries) {
    if (e.removed) {
      bool found;
      if (!cursor.find_rowid(e.rowid, &found) || (found && !db.tree.remove(cursor))) return false;
    } else if (e.changed) {
      Value values[5];
      values[0].borrow(ValueType::Text, e.type);
      values[1].borrow(ValueType::Text, e.name);
      values[2].borrow(ValueType::Text, e.table);
      values[3].set_integer(e.root);
      if (e.has_sql) values[4].borrow(ValueType::Text, e.sql);
      ByteBuffer record(allocator_);
      if (!encode_record(ArrayView<const Value>(values, 5), db.tree.encoding(), format >= 4, ArrayView<const bool>(), &record) || !db.tree.insert_row(cursor, e.rowid, record.view())) return false;
    }
  }
  return true;
}

// Removes the trees; those that move into the gaps are noted in the schema.
bool Definer::drop_roots(uint32_t database, Vec<uint32_t> roots) {
  AttachedDatabase& db = engine_.database(database);
  sort(roots.view(), [](uint32_t a, uint32_t b) { return a > b; });
  for (uint32_t root : roots) {
    if (root < 2) continue;
    uint32_t moved = 0;
    if (!db.tree.drop_tree(root, &moved)) return false;
    if (!moved) continue;
    Vec<Entry> entries;
    if (!read_entries(database, &entries)) return false;
    for (Entry& e : entries)
      if (e.root == static_cast<int64_t>(moved)) {
        e.root = root;
        e.changed = true;
      }
    if (!write_entries(database, entries)) return false;
  }
  return true;
}

// Takes the rows out of a table of the engine's own (sqlite_sequence, sqlite_stat1) that have a value in a column.
bool Definer::delete_where(uint32_t database, StringView table, uint32_t column, StringView value, bool case_matters) {
  AttachedDatabase& db = engine_.database(database);
  const Table* t = db.schema.find_table(table);
  if (!t || t->view || t->virtual_table || t->without_rowid) return true;
  Cursor cursor(db.tree);
  cursor.open(t->root, nullptr);
  if (!cursor.first()) return false;
  while (cursor.valid()) {
    Value v;
    bool present;
    if (!cursor.field(column, false, &v, &present)) return false;
    const bool fits = v.is_text() && (case_matters ? v.text().equals(value) : same_name(v.text(), value));
    int64_t id;
    if (!fits) {
      if (!cursor.next()) return false;
      continue;
    }
    if (!cursor.rowid(&id) || !db.tree.remove(cursor) || !cursor.seek_rowid(id)) return false;
  }
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// CREATE

bool Definer::create_table(Statement* s) {
  uint32_t database;
  if (!target_database(s, &database)) return false;
  const StringView name = s->name.text;
  if (!check_name(name)) return false;
  AttachedDatabase* db = &engine_.database(database);
  if (const Table* have = db->schema.find_table(name)) {
    if (s->if_exists) return true;
    return fault_.set(Code::Error, have->view ? "view " : "table ", s->name.token, " already exists");
  }
  if (db->schema.find_index(name)) return fault_.set(Code::Error, "there is already an index named ", name);
  const SchemaContext context{engine_, arena_, fault_, database, false};

  StringView sql;
  if (s->select) {
    // CREATE TABLE ... AS: the columns are those of the SELECT.
    Resolver resolver(engine_, arena_, fault_, program_);
    if (!resolver.resolve_select(s->select, nullptr, nullptr) || !resolver.name_shape(s->select, nullptr)) return false;
    const Select* shape = s->select->plan->parts[0];
    String text(allocator_);
    const auto quoted = [&](StringView n) {
      if (!needs_quotes(n)) return text.append(n);
      if (!text.push_back('"')) [[unlikely]] return false;
      for (char c : n)
        if ((c == '"' && !text.push_back('"')) || !text.push_back(c)) [[unlikely]] return false;
      return text.push_back('"');
    };
    uint64_t length = name.size();
    for (const ResultColumn& r : shape->result) {
      length += r.name.size() + 7;
      for (char c : r.name) length += c == '"';
    }
    const bool one_line = length + 2 < 50;
    if (!text.append("CREATE TABLE ") || !quoted(name) || !text.push_back('(')) [[unlikely]] return false;
    for (uint32_t i = 0; i < shape->result.count(); ++i) {
      const ResultColumn& r = shape->result[i];
      static constexpr const char* kTypes[] = {"", "", " TEXT", " NUM", " INT", " REAL"};
      if (!text.append(i == 0 ? (one_line ? "" : "\n  ") : one_line ? "," : ",\n  ") || !quoted(r.name) || !text.append(kTypes[static_cast<uint8_t>(r.affinity)])) [[unlikely]] return false;
    }
    if (!text.append(one_line ? ")" : "\n)") || !arena_.copy(text.view(), &sql)) [[unlikely]] return false;
  } else if (!make_text(&sql, "CREATE TABLE ", s->body)) {
    return false;
  }
  Table* table = nullptr;
  Statement* made = s;
  if (s->select) {
    Parser parser(arena_, fault_, engine_.stack(), sql);
    if (!parser.parse_statement(&made)) return false;
  }
  if (!build_table(context, *made, &table) || !engine_.start_writing(database)) return false;
  if (!db->tree.create_tree(!table->without_rowid, &table->root)) return false;
  if (table->primary) table->primary->root = table->root;
  if (!add_entry(database, "table", name, name, table->root, sql)) return false;
  // (the indexes of its constraints, in the order they were made)
  for (uint32_t number = 1; number <= table->indexes.count(); ++number) {
    for (Index* i : table->indexes) {
      String wanted(allocator_);
      if (!wanted.append("sqlite_autoindex_") || !wanted.append(name) || !wanted.push_back('_') || !wanted.append_uint(number)) [[unlikely]] return false;
      if (i->primary_tree || !i->name.equals(wanted.view())) continue;
      if (!db->tree.create_tree(false, &i->root) || !add_entry(database, "index", i->name, name, i->root, StringView())) return false;
    }
  }
  if (table->autoincrement && !db->schema.find_table("sqlite_sequence")) {
    uint32_t root;
    if (!db->tree.create_tree(true, &root) || !add_entry(database, "table", "sqlite_sequence", "sqlite_sequence", root, "CREATE TABLE sqlite_sequence(name,seq)")) return false;
  }
  if (s->select) {
    struct Store final : RowSink {
      Store(Changer& changer, const Table* table, allocators::IAllocator& allocator) : changer(changer), table(table), image(allocator), allocator(allocator) {}
      Changer& changer;
      const Table* table;
      RowImage image;
      allocators::IAllocator& allocator;
      Flow row(ArrayView<const Value> values) override {
        if (image.values.count() != values.size() && !image.values.resize(values.size())) [[unlikely]] return Flow::Fail;
        for (uint64_t i = 0; i < values.size(); ++i) {
          image.values[i] = values[i];
          if (!apply_affinity(allocator, &image.values[i], table->columns[i].affinity)) [[unlikely]] return Flow::Fail;
        }
        ++image.rowid;
        return changer.store_plain(table, image) ? Flow::Go : Flow::Fail;
      }
    } store(changer_, table, allocator_);
    Frame frame(engine_, arena_, program_);
    if (frame.run(s->select, store) == Flow::Fail) return false;
  }
  return engine_.bump_cookie(database);
}

bool Definer::create_index(Statement* s) {
  uint32_t database = 0;
  Table* table = nullptr;
  if (!s->schema.empty() && !database_of(s->schema, &database)) return false;
  if (s->schema.empty()) {
    const auto find = [&](uint32_t db) { return (table = engine_.database(db).schema.find_table(s->table.text)) != nullptr; };
    if (!find(0) && engine_.has_database(1) && find(1)) database = 1;
  } else {
    table = engine_.database(database).schema.find_table(s->table.text);
    if (database == 1 && !table) table = nullptr;
  }
  if (!table) return fault_.set(Code::Error, "no such table: ", engine_.database(database).name.view(), ".", s->table.text);
  if (table->is_system() || table->builtin != Builtin::None) return fault_.set(Code::Error, "table ", same_name(table->name, "sqlite_schema") ? StringView("sqlite_master") : table->name, " may not be indexed");
  if (table->view) return fault_.set(Code::Error, "views may not be indexed");
  if (table->virtual_table) return fault_.set(Code::Error, "virtual tables may not be indexed");
  const StringView name = s->name.text;
  if (!check_name(name)) return false;
  AttachedDatabase& db = engine_.database(database);
  if (engine_.database(0).schema.find_table(name) || db.schema.find_table(name)) return fault_.set(Code::Error, "there is already a table named ", name);
  if (db.schema.find_index(name)) return s->if_exists || fault_.set(Code::Error, "index ", name, " already exists");
  const SchemaContext context{engine_, arena_, fault_, database, false};
  Index* index = nullptr;
  StringView sql;
  if (!build_index(context, *s, table, &index) || !make_text(&sql, s->unique ? "CREATE UNIQUE INDEX " : "CREATE INDEX ", s->body)) return false;
  if (!engine_.start_writing(database) || !db.tree.create_tree(false, &index->root)) return false;
  if (!add_entry(database, "index", name, table->name, index->root, sql)) return false;
  return changer_.build_index(table, index) && engine_.bump_cookie(database);
}

bool Definer::create_view(Statement* s) {
  uint32_t database;
  if (!target_database(s, &database) || !check_name(s->name.text)) return false;
  AttachedDatabase& db = engine_.database(database);
  if (const Table* have = db.schema.find_table(s->name.text)) {
    if (s->if_exists) return true;
    return fault_.set(Code::Error, have->view ? "view " : "table ", s->name.token, " already exists");
  }
  if (db.schema.find_index(s->name.text)) return fault_.set(Code::Error, "there is already an index named ", s->name.text);
  bool variables = false;
  StringView other;
  walk_select(s->select, [&](Expr* e) {
    variables |= e->op == Op::Variable;
    return true;
  });
  if (variables) return fault_.set(Code::Error, "parameters are not allowed in views");
  // What is in one file cannot look into another.
  if (database != 1) {
    const StringView own = db.name.view();
    const auto look = [&](const Select* select, const auto& self) -> void {
      for (; select; select = select->prior)
        for (const SourceItem* i : select->from) {
          if (!i->schema.empty() && !same_name(i->schema.text, own)) other = i->schema.text;
          if (i->select) self(i->select, self);
        }
    };
    look(s->select, look);
    if (!other.empty()) return fault_.set(Code::Error, "view ", s->name.text, " cannot reference objects in database ", other);
  }
  StringView sql;
  if (!make_text(&sql, "CREATE VIEW ", s->body) || !engine_.start_writing(database)) return false;
  return add_entry(database, "view", s->name.text, s->name.text, 0, sql) && engine_.bump_cookie(database);
}

bool Definer::create_trigger(Statement* s) {
  uint32_t database;
  if (!s->schema.empty() && s->temp) return fault_.set(Code::Error, "temporary trigger may not have qualified name");
  if (!target_database(s, &database)) return false;
  Table* table = nullptr;
  uint32_t of = database;
  if (s->schema.empty()) {
    const auto find = [&](uint32_t db) { return (table = engine_.database(db).schema.find_table(s->table.text)) != nullptr; };
    if (!s->temp) {
      if (!find(0) && engine_.has_database(1) && find(1)) of = database = 1;   // (a trigger of a temporary table is temporary)
    } else if (!find_object(Name(), &of, find)) {
      table = nullptr;
    }
  } else {
    table = engine_.database(database).schema.find_table(s->table.text);
  }
  if (!table) return fault_.set(Code::Error, "no such table: ", engine_.database(s->temp ? 0 : database).name.view(), ".", s->table.text);
  if (table->virtual_table) return fault_.set(Code::Error, "cannot create triggers on virtual tables");
  if (!check_name(s->name.text)) return false;
  if (engine_.database(database).schema.find_trigger(s->name.text)) return s->if_exists || fault_.set(Code::Error, "trigger ", s->name.token, " already exists");
  if (table->is_system() || table->builtin != Builtin::None) return fault_.set(Code::Error, "cannot create trigger on system table");
  if (table->view && s->time != TriggerTime::InsteadOf) return fault_.set(Code::Error, "cannot create ", s->time == TriggerTime::Before ? "BEFORE" : "AFTER", " trigger on view: ", s->table.text);
  if (!table->view && s->time == TriggerTime::InsteadOf) return fault_.set(Code::Error, "cannot create INSTEAD OF trigger on table: ", s->table.text);
  StringView sql;
  if (!make_text(&sql, "CREATE TRIGGER ", s->body) || !engine_.start_writing(database)) return false;
  return add_entry(database, "trigger", s->name.text, table->name, 0, sql) && engine_.bump_cookie(database);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// DROP

bool Definer::drop_table(Statement* s) {
  const bool view = s->kind == StatementKind::DropView;
  Table* table = nullptr;
  uint32_t database = 0;
  if (!find_object(s->schema, &database, [&](uint32_t db) { return engine_.find_table(db, s->name.text, &table) && table != nullptr; })) {
    if (s->if_exists) return !fault_.any();
    if (s->schema.empty()) return fault_.set(Code::Error, view ? "no such view: " : "no such table: ", s->name.text);
    return fault_.set(Code::Error, view ? "no such view: " : "no such table: ", s->schema.text, ".", s->name.text);
  }
  if ((table->is_system() && !(table->name.size() >= 11 && same_name(table->name.first(11), "sqlite_stat"))) || table->builtin != Builtin::None)
    return fault_.set(Code::Error, "table ", same_name(table->name, "sqlite_schema") ? StringView("sqlite_master") : table->name, " may not be dropped");
  if (table->view && !view) return fault_.set(Code::Error, "use DROP VIEW to delete view ", table->name);
  if (!table->view && view) return fault_.set(Code::Error, "use DROP TABLE to delete table ", table->name);
  if (table->virtual_table) return fault_.set(Code::Error, "no such module: ", table->module);
  if (!engine_.start_writing(database) || !changer_.empty_for_drop(table)) return false;
  Vec<uint32_t> roots;
  if (!view) {
    if (!roots.push(arena_, table->root)) [[unlikely]] return false;
    for (const Index* i : table->indexes)
      if (!i->primary_tree && !roots.push(arena_, i->root)) [[unlikely]] return false;
    if (table->autoincrement && !delete_where(database, "sqlite_sequence", 0, table->name, true)) return false;
    if (!delete_where(database, "sqlite_stat1", 0, table->name, true)) return false;
  }
  Vec<Entry> entries;
  if (!read_entries(database, &entries)) return false;
  for (Entry& e : entries) e.removed = same_name(e.table, table->name);
  if (!write_entries(database, entries)) return false;
  if (database != 1 && engine_.has_database(1) && engine_.database(1).schema.triggers.count()) {
    Table* other = nullptr;
    if (!engine_.find_table(1, table->name, &other)) return false;
    if (!other && engine_.database(1).pager.page_count()) {
      if (!engine_.start_writing(1) || !read_entries(1, &entries)) return false;
      for (Entry& e : entries) e.removed = same_name(e.type, "trigger") && same_name(e.table, table->name);
      if (!write_entries(1, entries) || !engine_.bump_cookie(1)) return false;
    }
  }
  return drop_roots(database, roots) && engine_.bump_cookie(database);
}

bool Definer::drop_index(Statement* s) {
  uint32_t database = 0;
  Index* index = nullptr;
  if (!find_object(s->schema, &database, [&](uint32_t db) { return (index = engine_.database(db).schema.find_index(s->name.text)) != nullptr; })) {
    if (s->if_exists) return true;
    if (s->schema.empty()) return fault_.set(Code::Error, "no such index: ", s->name.text);
    return fault_.set(Code::Error, "no such index: ", s->schema.text, ".", s->name.text);
  }
  if (index->origin != 'c') return fault_.set(Code::Error, "index associated with UNIQUE or PRIMARY KEY constraint cannot be dropped");
  if (!engine_.start_writing(database) || !delete_where(database, "sqlite_stat1", 1, index->name, true)) return false;
  Vec<Entry> entries;
  if (!read_entries(database, &entries)) return false;
  for (Entry& e : entries) e.removed = same_name(e.type, "index") && same_name(e.name, index->name);
  Vec<uint32_t> roots;
  return write_entries(database, entries) && roots.push(arena_, index->root) && drop_roots(database, roots) && engine_.bump_cookie(database);
}

bool Definer::drop_trigger(Statement* s) {
  uint32_t database = 0;
  Trigger* trigger = nullptr;
  if (!find_object(s->schema, &database, [&](uint32_t db) { return (trigger = engine_.database(db).schema.find_trigger(s->name.text)) != nullptr; })) {
    if (s->if_exists) return true;
    if (s->schema.empty()) return fault_.set(Code::Error, "no such trigger: ", s->name.text);
    return fault_.set(Code::Error, "no such trigger: ", s->schema.text, ".", s->name.text);
  }
  Vec<Entry> entries;
  if (!engine_.start_writing(database) || !read_entries(database, &entries)) return false;
  for (Entry& e : entries) e.removed = same_name(e.type, "trigger") && same_name(e.name, trigger->name);
  return write_entries(database, entries) && engine_.bump_cookie(database);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// REINDEX and ANALYZE

bool Definer::reindex(Statement* s) {
  const auto rebuild = [&](uint32_t database, const Table* t, const Index* i) {
    uint64_t ignored;
    if (i->primary_tree) return true;
    return engine_.start_writing(database) && engine_.database(database).tree.clear_tree(i->root, &ignored) && changer_.build_index(t, i);
  };
  Collation collation = Collation::Binary;
  const bool all = s->name.empty();
  const bool by_collation = !all && s->schema.empty() && find_collation(s->name.text, &collation);
  if (all || by_collation) {
    for (uint32_t db = 0; db < engine_.database_count(); ++db) {
      if (!engine_.has_database(db)) continue;
      for (const Table* t : engine_.database(db).schema.tables)
        for (const Index* i : t->indexes) {
          bool uses = all;
          for (const IndexColumn& c : i->columns) uses |= c.column != kRowid && c.collation == collation;
          if (uses && !rebuild(db, t, i)) return false;
        }
    }
    return true;
  }
  uint32_t database = 0;
  Table* table = nullptr;
  if (find_object(s->schema, &database, [&](uint32_t db) { return engine_.find_table(db, s->name.text, &table) && table != nullptr; })) {
    for (const Index* i : table->indexes)
      if (!rebuild(database, table, i)) return false;
    return true;
  }
  if (fault_.any()) return false;
  Index* index = nullptr;
  if (find_object(s->schema, &database, [&](uint32_t db) { return (index = engine_.database(db).schema.find_index(s->name.text)) != nullptr; })) return rebuild(database, index->table, index);
  return fault_.set(Code::Error, "unable to identify the object to be reindexed");
}

bool Definer::analyze(Statement* s) {
  // ANALYZE, ANALYZE database, ANALYZE table, ANALYZE index
  int32_t only_database = -1;
  const Table* only_table = nullptr;
  const Index* only_index = nullptr;
  uint32_t found = 0;
  if (!s->name.empty()) {
    const int32_t db = s->schema.empty() ? engine_.find_database(s->name.text) : -1;
    if (db >= 0) {
      only_database = db;
    } else {
      Table* t = nullptr;
      Index* i = nullptr;
      if (find_object(s->schema, &found, [&](uint32_t d) { return (i = engine_.database(d).schema.find_index(s->name.text)) != nullptr; })) {
        only_index = i;
        only_table = i->table;
      } else if (find_object(s->schema, &found, [&](uint32_t d) { return engine_.find_table(d, s->name.text, &t) && t != nullptr; })) {
        only_table = t;
      } else {
        if (fault_.any()) return false;
        if (s->schema.empty()) return fault_.set(Code::Error, "no such table: ", s->name.text);
        return fault_.set(Code::Error, "no such table: ", s->schema.text, ".", s->name.text);
      }
      only_database = static_cast<int32_t>(found);
    }
  }
  for (uint32_t d = 0; d < engine_.database_count(); ++d) {
    if (!engine_.has_database(d) || (only_database >= 0 ? d != static_cast<uint32_t>(only_database) : d == 1)) continue;
    AttachedDatabase& db = engine_.database(d);
    if (!engine_.start_writing(d)) return false;
    const Table* stat = db.schema.find_table("sqlite_stat1");
    if (!stat) {
      static constexpr const char* kSql = "CREATE TABLE sqlite_stat1(tbl,idx,stat)";
      uint32_t root;
      if (!db.tree.create_tree(true, &root) || !add_entry(d, "table", "sqlite_stat1", "sqlite_stat1", root, kSql)) return false;
      Parser parser(arena_, fault_, engine_.stack(), kSql);
      Statement* create = nullptr;
      Table* made = nullptr;
      const SchemaContext context{engine_, arena_, fault_, d, true};
      if (!parser.parse_statement(&create) || !build_table(context, *create, &made)) return false;
      made->root = root;
      stat = made;
    } else if (only_index) {
      if (!delete_where(d, "sqlite_stat1", 1, only_index->name, true)) return false;
    } else if (only_table) {
      if (!delete_where(d, "sqlite_stat1", 0, only_table->name, true)) return false;
    } else {
      uint64_t ignored;
      if (!db.tree.clear_tree(stat->root, &ignored)) return false;
    }
    RowImage row(allocator_);
    if (!row.values.resize(stat->columns.count())) [[unlikely]] return false;
    {
      Cursor last(db.tree);
      last.open(stat->root, nullptr);
      if (!last.last() || (last.valid() && !last.rowid(&row.rowid))) return false;
    }
    const auto add = [&](const Table* t, const Index* i, StringView text) {
      for (Value& v : row.values) v.set_null();
      row.values[0].borrow(ValueType::Text, t->name);
      if (i) row.values[1].borrow(ValueType::Text, i->primary_tree ? t->name : i->name);
      row.values[2].borrow(ValueType::Text, text);
      ++row.rowid;
      return changer_.store_plain(stat, row);
    };
    for (const Table* t : db.schema.tables) {
      if (t->view || t->virtual_table || t->is_system() || t->builtin != Builtin::None || (only_table && t != only_table)) continue;
      uint64_t rows = 0;
      bool whole = false;   // an index over all rows was counted
      for (const Index* i : t->indexes) {
        if (only_index && i != only_index) continue;
        if (!i->unknown_collation.empty()) continue;
        whole |= !i->where;
        // How many different values the first columns have, for each number of them.
        const uint32_t n = i->key_columns;
        List<uint64_t> different(allocator_);
        List<Value> before(allocator_);
        if (!different.resize(n) || !before.resize(n)) [[unlikely]] return false;
        const KeyInfo key = i->key_info(db.tree.encoding());
        Cursor cursor(db.tree);
        cursor.open(i->root, &key);
        if (!cursor.first()) return false;
        for (rows = 0; cursor.valid(); ++rows) {
          if (engine_.cancelled()) [[unlikely]] return fault_.set(Code::Interrupt, "interrupted");
          bool changed = false;
          // (one that is unique is not looked at any more after the first value that is not NULL, like SQLite does it)
          const bool all_different = i->unique && n == 1 && rows && !before[0].is_null();
          different[0] += all_different;
          for (uint32_t k = 0; k < n && !all_different; ++k) {
            Value v;
            bool present;
            if (!cursor.field(k, true, &v, &present)) return false;
            changed = changed || (rows && compare_values(v, before[k], i->columns[k].collation, engine_.encoding()) != 0);
            different[k] += changed;
            if ((changed || rows == 0) && !v.own(allocator_)) [[unlikely]] return false;
            if (changed || rows == 0) before[k] = util::move(v);
          }
          if (!cursor.next()) return false;
        }
        if (rows == 0 && i->where) {   // (SQLite says so only for an index that leaves out rows)
          String none(allocator_);
          for (uint32_t k = 0; k <= n; ++k)
            if ((k && !none.push_back(' ')) || !none.push_back('0')) [[unlikely]] return false;
          if (!add(t, i, none.view())) return false;
        }
        if (rows == 0) continue;
        String text(allocator_);
        if (!text.append_uint(rows)) [[unlikely]] return false;
        for (uint32_t k = 0; k < n; ++k) {
          const uint64_t groups = different[k] + 1;
          uint64_t each = (rows + groups - 1) / groups;
          if (each == 2 && rows * 10 <= groups * 11) each = 1;
          if (!text.push_back(' ') || !text.append_uint(each)) [[unlikely]] return false;
        }
        if (!add(t, i, text.view())) return false;
      }
      if (!only_index && !whole) {
        if (!db.tree.count_entries(t->root, &rows)) return false;
        String text(allocator_);
        if (rows && (!text.append_uint(rows) || !add(t, nullptr, text.view()))) return false;
      }
    }
    if (!engine_.bump_cookie(d)) return false;
  }
  return true;
}

}  // namespace database::sqlite
