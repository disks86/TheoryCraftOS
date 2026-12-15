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

// ALTER TABLE. A table is its CREATE statement, so changing it means changing that text, and that of everything that names what is renamed.
#include "Database/Sqlite/Define.hpp"
#include "Database/Sqlite/Parser.hpp"
#include "Database/Sqlite/Sort.hpp"
#include "Database/Sqlite/Token.hpp"

namespace database::sqlite {

bool Definer::find_alterable(Statement* s, Table** out) {
  uint32_t database = 0;
  *out = nullptr;
  if (!find_object(s->schema, &database, [&](uint32_t db) { return engine_.find_table(db, s->name.text, out) && *out != nullptr; })) {
    if (s->schema.empty()) return fault_.set(Code::Error, "no such table: ", s->name.text);
    return fault_.set(Code::Error, "no such table: ", s->schema.text, ".", s->name.text);
  }
  return true;
}

namespace {

bool altered_system(Fault& fault, const Table& table) {
  if (!table.is_system() && table.builtin == Builtin::None) return true;
  return fault.set(Code::Error, "table ", same_name(table.name, "sqlite_schema") ? StringView("sqlite_master") : table.name, " may not be altered");
}

// Whether a default is a plain value, which is all that rows that are there already can have.
bool plain_value(const Expr* e) {
  while (e->op == Op::Plus || e->op == Op::Negate || e->op == Op::Cast || e->op == Op::Collate) e = e->left;
  return e->op == Op::Null || e->op == Op::Integer || e->op == Op::Real || e->op == Op::String || e->op == Op::Blob;
}

}  // namespace

bool Definer::find_names(const Entry& entry, uint32_t database, NameWatch& watch, StringView column, Vec<StringView>* out) {
  const Table& table = *watch.table;
  watch.found = Vec<StringView>();
  if (!entry.has_sql) return true;
  Parser parser(arena_, fault_, engine_.stack(), entry.sql);
  Statement* s = nullptr;
  if (!parser.parse_statement(&s)) return false;
  if (!s) return true;
  bool ok = true;
  const auto add = [&](const Name& name) { ok = ok && watch.found.push(arena_, name.token); };
  // In expressions of the table itself every name is one of its columns.
  const auto look = [&](Expr* root) {
    walk(root, [&](Expr* e) {
      if (e->op == Op::Name) {
        if (watch.quoted) {
          if (e->quoted && e->table.empty() && table.find_column(e->name.text) < 0 && !is_rowid_name(e->name.text)) add(e->name);
        } else if (watch.whole_table) {
          if (!e->table.token.empty() && same_name(e->table.text, table.name)) add(e->table);
        } else if (same_name(e->name.text, column)) {
          add(e->name);
        }
      } else if (e->op == Op::String && !watch.whole_table && !watch.quoted && same_name(e->text, column) && e->parenthesized) {
        add(Name{e->text, e->span});
      }
      return true;
    });
  };
  const auto listed = [&](const Vec<Name>& names) {
    if (watch.whole_table || watch.quoted) return;
    for (const Name& n : names)
      if (same_name(n.text, column)) add(n);
  };
  switch (s->kind) {
    case StatementKind::CreateTable: {
      if (!s->definition) break;
      const bool own = database == table.database && same_name(entry.name, table.name);
      if (own) {
        if (watch.whole_table) add(s->name);
        for (const ColumnDef& c : s->definition->columns) {
          if (!watch.whole_table && same_name(c.name.text, column)) add(c.name);
          look(c.generated);
        }
        for (const KeyDef& k : s->definition->keys)
          for (const IndexedColumn& c : k.columns) look(c.expr);
        for (const CheckDef& c : s->definition->checks) look(c.expr);
      }
      for (const ForeignKeyDef& k : s->definition->foreign_keys) {
        if (own) listed(k.columns);
        if (watch.quoted || database != table.database || !same_name(k.parent.text, table.name)) continue;
        if (watch.whole_table) add(k.parent);
        listed(k.parent_columns);
      }
      break;
    }
    case StatementKind::CreateIndex:
      if (database != table.database || !same_name(s->table.text, table.name)) break;
      if (watch.whole_table) add(s->table);
      for (const IndexedColumn& c : s->indexed) look(c.expr);
      look(s->index_where);
      break;
    case StatementKind::CreateView: {
      Program program;
      Resolver resolver(engine_, arena_, fault_, program, database == 1 ? -1 : static_cast<int32_t>(database));
      resolver.watch(&watch);
      if (!resolver.resolve_select(s->select, nullptr, nullptr)) return false;
      break;
    }
    case StatementKind::CreateTrigger: {
      Trigger trigger;
      trigger.name = entry.name;
      trigger.table = entry.table;
      trigger.sql = entry.sql;
      trigger.database = database;
      Table* of = nullptr;
      if (!engine_.find_table_anywhere(s->table.text, database == 1 ? -1 : static_cast<int32_t>(database), &of)) return false;
      if (!of) return fault_.set(Code::Error, "no such table: ", engine_.database(database).name.view(), ".", s->table.text);
      if (!changer_.examine_trigger(&trigger, of, arena_, &watch, &s)) return false;
      if (of == &table) {
        if (watch.whole_table) add(s->table);
        listed(s->update_of);
      }
      for (const Statement* step : s->steps) {
        if (!step->target || !same_name(step->target->name.text, table.name)) continue;
        listed(step->columns);
        for (const Assignment& a : step->set) listed(a.columns);
        for (const Upsert* u : step->upserts)
          for (const Assignment& a : u->set) listed(a.columns);
      }
      break;
    }
    default: break;
  }
  if (!ok) [[unlikely]] return false;
  // Those that are in this text (a view that is used here has its own), each once, in order.
  Vec<StringView> all;
  for (const StringView& t : watch.found) {
    if (t.data() < entry.sql.data() || t.data() >= entry.sql.data() + entry.sql.size()) continue;
    bool there = false;
    for (const StringView& have : all) there |= have.data() == t.data();
    if (!there && !all.push(arena_, t)) [[unlikely]] return false;
  }
  sort(all.view(), [](const StringView& a, const StringView& b) { return a.data() < b.data(); });
  *out = all;
  return true;
}

bool Definer::replace_names(StringView sql, const Vec<StringView>& places, const Name& new_name, bool quote, StringView* out) {
  String text(allocator_), quoted(allocator_);
  if (!quoted.push_back('"')) [[unlikely]] return false;
  for (char c : new_name.text)
    if ((c == '"' && !quoted.push_back('"')) || !quoted.push_back(c)) [[unlikely]] return false;
  if (!quoted.push_back('"')) [[unlikely]] return false;
  uint64_t at = 0;
  for (const StringView& place : places) {
    const uint64_t start = static_cast<uint64_t>(place.data() - sql.data());
    const char first = place.empty() ? '"' : place[0];
    const bool plain = !(first == '"' || first == '\'' || first == '[' || first == '`');
    if (!text.append(sql.substr(at, start - at)) || !text.append(!quote && plain ? new_name.text : quoted.view())) [[unlikely]] return false;
    at = start + place.size();
    // (what follows must not run into the quotes)
    if ((quote || !plain) && at < sql.size() && sql[at] == '"' && !text.push_back(' ')) [[unlikely]] return false;
  }
  return text.append(sql.substr(at)) && arena_.copy(text.view(), out);
}

bool Definer::fix_quotes(uint32_t database) {
  for (uint32_t round = 0; round < 2; ++round) {
    const uint32_t db = round ? 1 : database;
    if ((round && database == 1) || !engine_.has_database(db) || engine_.database(db).pager.page_count() == 0) continue;
    Vec<Entry> entries;
    if (!read_entries(db, &entries)) return false;
    bool any = false;
    for (Entry& e : entries) {
      if (!e.has_sql) continue;
      NameWatch watch;
      Table nothing;
      Table* of = same_name(e.type, "table") || same_name(e.type, "index") ? engine_.database(db).schema.find_table(e.table) : nullptr;
      watch.table = of ? of : &nothing;
      watch.quoted = true;
      Vec<StringView> places;
      if (!find_names(e, db, watch, StringView(), &places)) {
        if (!fault_.any() || primary_code(fault_.code()) != Code::Error) return false;
        fault_.clear();          // (one that does not work as it is stays so)
        continue;
      }
      if (!places.count()) continue;
      String text(allocator_);
      uint64_t at = 0;
      for (const StringView& p : places) {
        const uint64_t start = static_cast<uint64_t>(p.data() - e.sql.data());
        if (!text.append(e.sql.substr(at, start - at)) || !text.push_back('\'')) [[unlikely]] return false;
        for (uint64_t i = 1; i + 1 < p.size(); ++i) {
          if (p[i] == '\'' && !text.push_back('\'')) [[unlikely]] return false;
          i += p[i] == '"';      // (two of them are one)
          if (!text.push_back(p[i])) [[unlikely]] return false;
        }
        if (!text.push_back('\'')) [[unlikely]] return false;
        at = start + p.size();
        if (at < e.sql.size() && e.sql[at] == '\'' && !text.push_back(' ')) [[unlikely]] return false;
      }
      if (!text.append(e.sql.substr(at)) || !arena_.copy(text.view(), &e.sql)) [[unlikely]] return false;
      e.changed = any = true;
    }
    if (any && (!write_entries(db, entries) || !engine_.bump_cookie(db) || !engine_.ensure_schema(db))) return false;
  }
  return true;
}

bool Definer::test_schema(uint32_t database, const char* when, bool strict) {
  struct Strict {
    Strict(Engine& engine, bool strict) : engine(engine) { engine.quoted_text = !strict; }
    ~Strict() { engine.quoted_text = true; }
    Engine& engine;
  } quotes(engine_, strict);
  String reason(allocator_);
  const auto fail = [&](StringView type, StringView name) {
    if (primary_code(fault_.code_or_memory()) != Code::Error && primary_code(fault_.code_or_memory()) != Code::Corrupt) return false;
    if (!reason.assign(fault_.message())) [[unlikely]] return false;
    // (reading the schema says it in its own way)
    String prefix(allocator_);
    if (!prefix.append("malformed database schema (") || !prefix.append(name) || !prefix.append(") - ")) [[unlikely]] return false;
    const StringView text = reason.view().starts_with(prefix.view()) ? reason.view().substr(prefix.size()) : reason.view();
    fault_.clear();
    return fault_.set(Code::Error, "error in ", type, " ", name, when, ": ", text);
  };
  for (uint32_t round = 0; round < 2; ++round) {
    const uint32_t db = round ? 1 : database;
    if ((round && database == 1) || !engine_.has_database(db)) continue;
    Vec<Entry> entries;
    if (!read_entries(db, &entries)) return false;
    if (!engine_.ensure_schema(db)) {
      for (const Entry& e : entries) {
        String prefix(allocator_);
        if (!prefix.append("malformed database schema (") || !prefix.append(e.name) || !prefix.append(") - ")) [[unlikely]] return false;
        if (fault_.message().starts_with(prefix.view())) return fail(e.type, e.name);
      }
      return false;
    }
    for (const Entry& e : entries) {
      if (!e.has_sql || !(same_name(e.type, "view") || same_name(e.type, "trigger"))) continue;
      NameWatch nothing;
      Table none;
      nothing.table = &none;
      nothing.whole_table = true;
      Vec<StringView> ignored;
      if (!find_names(e, db, nothing, StringView(), &ignored)) return fail(e.type, e.name);
    }
  }
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

bool Definer::rename_everywhere(Table* table, int32_t column, const Name& new_name, bool quote) {
  const uint32_t database = table->database;
  const StringView old_column = column >= 0 ? table->columns[column].name : StringView();
  const StringView old_name = table->name;
  for (uint32_t round = 0; round < 2; ++round) {
    const uint32_t db = round ? 1 : database;
    if ((round && database == 1) || !engine_.has_database(db) || engine_.database(db).pager.page_count() == 0) continue;
    Vec<Entry> entries;
    if (!engine_.start_writing(db) || !read_entries(db, &entries)) return false;
    bool any = false;
    for (Entry& e : entries) {
      NameWatch watch;
      watch.table = table;
      watch.column = column == table->rowid_column && column >= 0 ? column : column;
      watch.whole_table = column < 0;
      Vec<StringView> places;
      if (!find_names(e, db, watch, old_column, &places)) {
        if (fault_.any() && primary_code(fault_.code()) == Code::Error) {
          String reason(allocator_);
          if (!reason.assign(fault_.message())) [[unlikely]] return false;
          fault_.clear();
          return fault_.set(Code::Error, "error in ", e.type, " ", e.name, ": ", reason);
        }
        return false;
      }
      if (places.count()) {
        if (!replace_names(e.sql, places, new_name, quote, &e.sql)) [[unlikely]] return false;
        e.changed = true;
      }
      if (column < 0 && same_name(e.table, old_name) && (db == database || same_name(e.type, "trigger"))) {
        e.table = new_name.text;
        e.changed = true;
        if (same_name(e.type, "table")) e.name = new_name.text;
        static constexpr StringView kAuto("sqlite_autoindex_");
        if (same_name(e.type, "index") && e.name.starts_with(kAuto) && !e.has_sql) {
          String name(allocator_);
          if (!name.append(kAuto) || !name.append(new_name.text) || !name.append(e.name.substr(kAuto.size() + old_name.size())) || !arena_.copy(name.view(), &e.name)) [[unlikely]] return false;
        }
      }
      any |= e.changed;
    }
    if (!any) continue;
    if (!write_entries(db, entries) || !engine_.bump_cookie(db)) return false;
  }
  return true;
}

bool Definer::rename_table(Statement* s) {
  Table* table;
  if (!find_alterable(s, &table)) return false;
  const uint32_t database = table->database;
  AttachedDatabase& db = engine_.database(database);
  const StringView name = s->new_name.text;
  Table* other = nullptr;
  if (!engine_.find_table(database, name, &other)) return false;
  if (other || db.schema.find_index(name)) return fault_.set(Code::Error, "there is already another table or index with this name: ", name);
  if (!altered_system(fault_, *table) || !check_name(name)) return false;
  if (table->view) return fault_.set(Code::Error, "view ", table->name, " may not be altered");
  if (table->virtual_table) return fault_.set(Code::Error, "no such module: ", table->module);
  StringView old_name;
  if (!arena_.copy(table->name, &old_name) || !engine_.start_writing(database) || !test_schema(database, "")) return false;
  const bool sequence = table->autoincrement;
  // sqlite_sequence goes by name too.
  const Table* names = sequence ? db.schema.find_table("sqlite_sequence") : nullptr;
  if (names && !names->without_rowid && !names->view && !names->virtual_table) {
    Cursor cursor(db.tree);
    cursor.open(names->root, nullptr);
    if (!cursor.first()) return false;
    RowImage row(allocator_);
    while (cursor.valid()) {
      if (!changer_.read_row(*names, cursor, &row)) return false;
      if (row.values[0].is_text() && row.values[0].text().equals(old_name)) {
        row.values[0].borrow(ValueType::Text, name);
        if (!changer_.store_plain(names, row)) return false;
      }
      if (!cursor.next()) return false;
    }
  }
  return rename_everywhere(table, -1, s->new_name, true) && test_schema(database, " after rename");
}

bool Definer::rename_column(Statement* s) {
  Table* table;
  if (!find_alterable(s, &table) || !altered_system(fault_, *table)) return false;
  if (table->view) return fault_.set(Code::Error, "cannot rename columns of view \"", table->name, "\"");
  if (table->virtual_table) return fault_.set(Code::Error, "cannot rename columns of virtual table \"", table->name, "\"");
  const int32_t column = table->find_column(s->table.text);
  if (column < 0) return fault_.set(Code::Error, "no such column: \"", s->table.text, "\"");
  const uint32_t database = table->database;
  const char first = s->new_name.token.empty() ? 'x' : s->new_name.token[0];
  const bool quote = first == '"' || first == '\'' || first == '[' || first == '`';
  if (!engine_.start_writing(database) || !test_schema(database, "") || !fix_quotes(database) || !find_alterable(s, &table)) return false;
  return rename_everywhere(table, column, s->new_name, quote) && test_schema(database, " after rename", true);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

bool Definer::end_of_columns(const Table& table, const Statement& create, uint64_t* out) {
  const StringView last = create.definition->columns.back().span;
  uint64_t at = static_cast<uint64_t>(last.data() + last.size() - table.sql.data());
  if (at > table.sql.size()) [[unlikely]] return fault_.corrupt();
  const Token next = next_token(table.sql, &at);
  *out = at - next.text.size();
  return true;
}

bool Definer::add_column(Statement* s) {
  Table* table;
  if (!find_alterable(s, &table)) return false;
  if (table->virtual_table) return fault_.set(Code::Error, "virtual tables may not be altered");
  if (table->view) return fault_.set(Code::Error, "Cannot add a column to a view");
  if (!altered_system(fault_, *table)) return false;
  const uint32_t database = table->database;
  AttachedDatabase& db = engine_.database(database);
  const ColumnDef& c = *s->column;

  Parser parser(arena_, fault_, engine_.stack(), table->sql);
  Statement* create = nullptr;
  uint64_t place;
  if (!parser.parse_statement(&create) || !create || !create->definition || !end_of_columns(*table, *create, &place)) return false;
  String sql(allocator_);
  StringView changed;
  if (!sql.append(table->sql.first(place)) || !sql.append(", ") || !sql.append(c.span) || !sql.append(table->sql.substr(place)) || !arena_.copy(sql.view(), &changed)) [[unlikely]] return false;
  if (table->find_column(c.name.text) >= 0) return fault_.set(Code::Error, "duplicate column name: ", c.name.text);
  if (c.primary_key) return fault_.set(Code::Error, "Cannot add a PRIMARY KEY column");
  if (c.unique) return fault_.set(Code::Error, "Cannot add a UNIQUE column");
  Parser again(arena_, fault_, engine_.stack(), changed);
  Table* made = nullptr;
  if (!again.parse_statement(&create)) return false;
  if (!create || !create->definition) [[unlikely]] return fault_.corrupt();
  const SchemaContext context{engine_, arena_, fault_, database, true};
  if (!build_table(context, *create, &made)) return false;
  made->root = table->root;
  if (made->primary) made->primary->root = table->root;
  const Column& column = made->columns.back();
  if (!column.unknown_collation.empty()) return fault_.set(Code::Error, "no such collation sequence: ", column.unknown_collation);
  uint64_t rows = 0;
  if (!db.tree.count_entries(table->root, &rows)) return false;
  if (rows) {
    if (column.generated) {
      if (column.stored) return fault_.set(Code::Error, "cannot add a STORED column");
    } else {
      Value v;
      Frame frame(engine_, arena_, program_);
      const bool plain = !column.default_expr || plain_value(column.default_expr);
      if (column.default_expr && plain && !frame.eval(column.default_expr, &v)) return false;
      if (engine_.settings().foreign_keys && s->definition->foreign_keys.count() && (!plain || !v.is_null())) return fault_.set(Code::Error, "Cannot add a REFERENCES column with non-NULL default value");
      if (column.not_null && plain && v.is_null()) return fault_.set(Code::Error, "Cannot add a NOT NULL column with default value NULL");
      if (!plain) return fault_.set(Code::Error, "Cannot add a column with non-constant default");
    }
  }
  if (!engine_.start_writing(database)) return false;
  Vec<Entry> entries;
  if (!read_entries(database, &entries)) return false;
  for (Entry& e : entries)
    if (same_name(e.type, "table") && same_name(e.name, table->name)) {
      e.sql = changed;
      e.changed = true;
    }
  if (!write_entries(database, entries)) return false;
  // (older files do not expect rows that are too short)
  uint32_t format;
  if (!db.tree.get_meta(Meta::SchemaFormat, &format) || (format < 3 && !db.tree.set_meta(Meta::SchemaFormat, 3))) return false;
  if (rows && (s->definition->checks.count() || (column.generated && column.not_null) || made->strict)) {
    // The rows that are there have to fit.
    Checker checker(engine_, database, 1);
    if (!checker.run(changer_, made, true)) return false;
    if (checker.messages().count()) {
      const StringView what = checker.messages()[0].view();
      if (what.starts_with("CHECK")) return fault_.set(Code::ConstraintTrigger, "CHECK constraint failed");
      if (what.starts_with("non-")) return fault_.set(Code::ConstraintTrigger, "type mismatch on DEFAULT");
      return fault_.set(Code::ConstraintTrigger, "NOT NULL constraint failed");
    }
  }
  return engine_.bump_cookie(database);
}

bool Definer::drop_column(Statement* s) {
  Table* table;
  if (!find_alterable(s, &table) || !altered_system(fault_, *table)) return false;
  if (table->view) return fault_.set(Code::Error, "cannot drop column from view \"", table->name, "\"");
  if (table->virtual_table) return fault_.set(Code::Error, "cannot drop column from virtual table \"", table->name, "\"");
  const int32_t column = table->find_column(s->table.text);
  if (column < 0) return fault_.set(Code::Error, "no such column: \"", s->table.text, "\"");
  const uint32_t at = static_cast<uint32_t>(column);
  if (table->columns[at].primary) return fault_.set(Code::Error, "cannot drop PRIMARY KEY column: \"", s->table.text, "\"");
  if (table->columns[at].unique) return fault_.set(Code::Error, "cannot drop UNIQUE column: \"", s->table.text, "\"");
  if (table->columns.count() <= 1) return fault_.set(Code::Error, "cannot drop column \"", s->table.text, "\": no other columns exist");
  const uint32_t database = table->database, root = table->root;
  AttachedDatabase& db = engine_.database(database);
  if (!engine_.start_writing(database) || !test_schema(database, "") || !fix_quotes(database) || !find_alterable(s, &table)) return false;

  // The text without the column.
  StringView old_sql, name;
  if (!arena_.copy(table->sql, &old_sql) || !arena_.copy(table->name, &name)) [[unlikely]] return false;
  Parser parser(arena_, fault_, engine_.stack(), old_sql);
  Statement* create = nullptr;
  if (!parser.parse_statement(&create)) return false;
  if (!create || !create->definition) [[unlikely]] return fault_.corrupt();
  const SchemaContext context{engine_, arena_, fault_, database, true};
  Table* before = nullptr;
  if (!build_table(context, *create, &before)) return false;   // (the one in the schema goes when that is read again)
  before->root = root;
  if (before->primary) before->primary->root = root;
  uint64_t from = static_cast<uint64_t>(create->definition->columns[at].name.token.data() - old_sql.data()), to;
  if (at + 1 < create->definition->columns.count()) {
    to = static_cast<uint64_t>(create->definition->columns[at + 1].name.token.data() - old_sql.data());
  } else {
    before->sql = old_sql;
    if (!end_of_columns(*before, *create, &to)) return false;
    while (from > 0 && old_sql[from] != ',') --from;
  }
  String sql(allocator_);
  StringView changed;
  if (!sql.append(old_sql.first(from)) || !sql.append(old_sql.substr(to)) || !arena_.copy(sql.view(), &changed)) [[unlikely]] return false;
  const bool virtual_column = before->columns[at].is_virtual();
  Vec<Entry> entries;
  if (!read_entries(database, &entries)) return false;
  for (Entry& e : entries)
    if (same_name(e.type, "table") && same_name(e.name, name)) {
      e.sql = changed;
      e.changed = true;
    }
  if (!write_entries(database, entries) || !engine_.bump_cookie(database) || !test_schema(database, " after drop column", true)) return false;
  if (virtual_column) return true;

  // The rows without it.
  Table* after = db.schema.find_table(name);
  Table* bare = after ? arena_.make<Table>(*after) : nullptr;
  if (!bare) [[unlikely]] return fault_.corrupt();
  bare->indexes = Vec<Index*>();   // (they stay as they are)
  KeyInfo key;
  if (before->without_rowid) key = before->primary->key_info(db.tree.encoding());
  Cursor cursor(db.tree);
  cursor.open(root, before->without_rowid ? &key : nullptr);
  if (!cursor.first()) return false;
  RowImage old(allocator_), fresh(allocator_);
  while (cursor.valid()) {
    if (engine_.cancelled()) [[unlikely]] return fault_.set(Code::Interrupt, "interrupted");
    if (!changer_.read_row(*before, cursor, &old) || !fresh.values.resize(bare->columns.count())) return false;
    for (uint32_t c = 0, k = 0; c < before->columns.count(); ++c)
      if (c != at) fresh.values[k++] = old.values[c];
    fresh.rowid = old.rowid;
    if (!changer_.store_plain(bare, fresh) || !cursor.next()) return false;
  }
  return true;
}

}  // namespace database::sqlite
