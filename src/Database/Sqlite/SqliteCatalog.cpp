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

// What an SQLite database holds, as lists for a browser.
#include "Database/Sqlite/SqliteConnection.hpp"

namespace database::sqlite {

namespace {

constexpr DbObjectKind kObjects[] = {DbObjectKind::Table, DbObjectKind::View, DbObjectKind::Trigger};
constexpr DbObjectKind kTableParts[] = {DbObjectKind::Column, DbObjectKind::Key, DbObjectKind::ForeignKey, DbObjectKind::Index, DbObjectKind::Trigger};

bool is_system_name(StringView name) { return name.size() >= 7 && same_name(name.first(7), "sqlite_"); }

// "(a, b DESC, <expression>)"
bool append_columns(String* out, const Index& index) {
  if (!out->push_back('(')) return false;
  for (uint32_t i = 0; i < index.key_columns; ++i) {
    const IndexColumn& c = index.columns[i];
    const StringView name = c.column >= 0 ? index.table->columns[static_cast<uint64_t>(c.column)].name : c.column == kRowid ? StringView("rowid") : StringView("<expression>");
    if ((i && !out->append(", ")) || !out->append(name) || (c.descending && !out->append(" DESC"))) return false;
  }
  return out->push_back(')');
}

bool name_before(const DbObject& a, const DbObject& b) { return a.name.view() < b.name.view(); }

}  // namespace

DbCatalogShape SqliteConnection::catalog_shape() const {
  DbCatalogShape shape;
  shape.objects = kObjects;
  shape.table_parts = kTableParts;
  return shape;
}

bool SqliteConnection::find_for_catalog(StringView name, Table** out) {
  if (!engine_.find_table_anywhere(name, -1, out)) return false;
  return *out || engine_.fault().set(Code::Error, "no such table: ", name);
}

DbStatus SqliteConnection::list_objects(DbObjectKind kind, const DbScope& scope, DbObjectList* out) {
  out->clear();
  if (!open_) return closed();
  error_.clear();
  clear_cancel();
  SchemaLook look(engine_);
  if (!look.ok()) return fail();
  const auto add = [&](StringView name, DbObject** made) {
    DbObject object(allocator_);
    object.kind = kind;
    if (!object.name.assign(name) || !out->push_back(util::move(object))) [[unlikely]] return false;
    *made = &(*out)[out->count() - 1];
    return true;
  };
  const auto list = [&] {
    DbObject* o;
    if (kind == DbObjectKind::Table || kind == DbObjectKind::View || kind == DbObjectKind::Trigger) {
      for (uint32_t i = 0; i < 2; ++i) {   // (what is attached by hand is not part of the database that was opened)
        if (!engine_.has_database(i)) continue;
        const Schema& schema = engine_.database(i).schema;
        if (kind == DbObjectKind::Trigger) {
          for (const Trigger* t : schema.triggers) {
            if (!scope.object.empty() && !same_name(scope.object, t->table)) continue;
            static constexpr const char* kTimes[] = {"BEFORE ", "AFTER ", "INSTEAD OF "};
            static constexpr const char* kEvents[] = {"INSERT", "UPDATE", "DELETE"};
            if (!add(t->name, &o) || !o->detail.append(kTimes[static_cast<uint32_t>(t->time)]) || !o->detail.append(kEvents[static_cast<uint32_t>(t->event)])) return false;
            if (scope.object.empty() && (!o->detail.append(" ON ") || !o->detail.append(t->table))) return false;
          }
          continue;
        }
        for (const Table* t : schema.tables) {
          if (t->view != (kind == DbObjectKind::View)) continue;
          if (!add(t->builtin == Builtin::Schema && i == 1 ? StringView("sqlite_temp_schema") : t->builtin == Builtin::Schema ? StringView("sqlite_schema") : t->name, &o)) return false;
          o->system = is_system_name(t->name);
          if (i == 1 && !o->detail.append("temporary")) return false;
          if (t->virtual_table && !(o->detail.append("virtual table, ") && o->detail.append(t->module))) return false;
        }
      }
      for (uint64_t i = 1; i < out->count(); ++i)   // by name (the schema has them in the order they were made)
        for (uint64_t k = i; k > 0 && name_before((*out)[k], (*out)[k - 1]); --k) {
          DbObject later(util::move((*out)[k - 1]));
          (*out)[k - 1] = util::move((*out)[k]);
          (*out)[k] = util::move(later);
        }
      return true;
    }
    Table* t;
    if (!find_for_catalog(scope.object, &t)) return false;
    if (kind == DbObjectKind::Column) {
      const auto column = [&](StringView name, StringView type, bool key, bool nullable) {
        if (!add(name, &o) || !o->detail.assign(type)) return false;
        o->primary_key = key;
        o->nullable = nullable;
        return true;
      };
      if (t->view) {   // (the columns of a view come from its SELECT)
        struct Columns final : RowSink {
          decltype(column)* take;
          Flow row(ArrayView<const Value> v) override { return (*take)(v[1].text(), v[2].text(), false, true) ? Flow::Go : Flow::Fail; }
        } columns;
        columns.take = &column;
        const Value name = Value::borrowed_text(t->name);
        uint32_t id;
        Arena arena(allocator_);
        Vec<StringView> names;
        bool argument;
        return engine_.pragma_table("table_info", arena, &id, &names, &argument) && engine_.pragma_rows(id, engine_.database(t->database).name.view(), &name, columns);
      }
      for (const Column& c : t->columns)
        if (!column(c.name, c.type, c.primary != 0, !(c.not_null || (t->without_rowid && c.primary) || (c.primary && t->rowid_column == c.position && t->rowid_column >= 0)))) return false;
      return true;
    }
    if (kind == DbObjectKind::Key) {
      uint32_t parts = 0;
      for (const Column& c : t->columns) parts += c.primary != 0;
      if (parts) {
        if (!add("PRIMARY KEY", &o) || !o->detail.push_back('(')) return false;
        for (uint32_t at = 1; at <= parts; ++at)
          for (const Column& c : t->columns)
            if (c.primary == at && ((at > 1 && !o->detail.append(", ")) || !o->detail.append(c.name))) return false;
        if (!o->detail.append(t->autoincrement ? ") AUTOINCREMENT" : ")")) return false;
      }
      for (uint32_t i = t->indexes.count(); i-- > 0;) {
        const Index& x = *t->indexes[i];
        if (x.origin == 'u' && !(add(x.name, &o) && o->detail.append("UNIQUE ") && append_columns(&o->detail, x))) return false;
      }
      uint32_t number = 0;
      for (const Check& c : t->checks) {
        String name(allocator_);
        ++number;
        if (c.name.empty() ? !(name.append("CHECK ") && name.append_uint(number)) : !name.assign(c.name)) return false;
        if (!add(name.view(), &o) || !o->detail.append("CHECK (") || !o->detail.append(c.text) || !o->detail.push_back(')')) return false;
      }
      return true;
    }
    if (kind == DbObjectKind::ForeignKey) {
      for (uint32_t i = t->foreign_keys.count(); i-- > 0;) {   // in the order of the table's statement
        const ForeignKey& f = *t->foreign_keys[i];
        String name(allocator_);
        for (uint32_t k = 0; k < f.columns.count(); ++k) {
          const int32_t c = f.columns[k] < 0 ? t->rowid_column : f.columns[k];
          if ((k && !name.append(", ")) || !name.append(t->columns[static_cast<uint64_t>(c)].name)) return false;
        }
        if (!add(name.view(), &o) || !o->detail.append("-> ") || !o->detail.append(f.parent)) return false;
        for (uint32_t k = 0; k < f.parent_columns.count(); ++k)
          if (!o->detail.append(k ? ", " : " (") || !o->detail.append(f.parent_columns[k])) return false;
        if (f.parent_columns.count() && !o->detail.push_back(')')) return false;
        static constexpr const char* kActions[] = {"", "RESTRICT", "SET NULL", "SET DEFAULT", "CASCADE"};
        const auto action = [&](const char* event, ForeignKeyDef::Action a) {
          const char* text = a == ForeignKeyDef::Action::Restrict ? kActions[1] : a == ForeignKeyDef::Action::SetNull ? kActions[2] : a == ForeignKeyDef::Action::SetDefault ? kActions[3]
                             : a == ForeignKeyDef::Action::Cascade ? kActions[4] : kActions[0];
          return !*text || (o->detail.append(event) && o->detail.append(text));
        };
        if (!action(" ON DELETE ", f.on_delete) || !action(" ON UPDATE ", f.on_update)) return false;
      }
      return true;
    }
    for (uint32_t i = t->indexes.count(); i-- > 0;) {
      const Index& x = *t->indexes[i];
      if (!add(x.name, &o) || (x.unique && !o->detail.append("UNIQUE ")) || !append_columns(&o->detail, x) || (x.where && !(o->detail.append(" WHERE ") && o->detail.append(x.where_text)))) return false;
      o->system = x.origin != 'c';   // (made by a constraint, and gone only with it)
    }
    return true;
  };
  switch (kind) {
    case DbObjectKind::Table: case DbObjectKind::View: case DbObjectKind::Trigger: case DbObjectKind::Column: case DbObjectKind::Key: case DbObjectKind::ForeignKey: case DbObjectKind::Index: break;
    default: return fail(DbStatus::NotSupported, "SQLite has no objects of this kind");
  }
  if (list()) return DbStatus::Ok;
  out->clear();
  return fail();
}

DbStatus SqliteConnection::object_definition(DbObjectKind kind, const DbScope& scope, String* out) {
  out->clear();
  if (!open_) return closed();
  error_.clear();
  clear_cancel();
  SchemaLook look(engine_);
  if (!look.ok()) return fail();
  StringView sql;
  if (kind == DbObjectKind::Table || kind == DbObjectKind::View) {
    Table* t;
    if (!find_for_catalog(scope.object, &t)) return fail();
    if (t->builtin == Builtin::Schema) sql = "CREATE TABLE sqlite_schema(\n  type TEXT,\n  name TEXT,\n  tbl_name TEXT,\n  rootpage INT,\n  sql TEXT\n)";
    else sql = t->sql;
  } else if (kind == DbObjectKind::Index || kind == DbObjectKind::Trigger) {
    bool found = false;
    for (uint32_t i = 0; i < 2 && !found; ++i) {
      if (!engine_.has_database(i)) continue;
      const Schema& schema = engine_.database(i).schema;
      if (const Index* x = kind == DbObjectKind::Index ? schema.find_index(scope.object) : nullptr) {
        found = true;
        sql = x->sql;
        if (sql.empty()) return fail(DbStatus::NotSupported, "this index belongs to a constraint of its table: it has no statement of its own");
      } else if (const Trigger* t = kind == DbObjectKind::Trigger ? schema.find_trigger(scope.object) : nullptr) {
        found = true;
        sql = t->sql;
      }
    }
    if (!found) return (void)engine_.fault().set(Code::Error, kind == DbObjectKind::Index ? "no such index: " : "no such trigger: ", scope.object), fail();
  } else {
    return fail(DbStatus::NotSupported, "SQLite has no statement for objects of this kind");
  }
  return out->assign(sql) ? DbStatus::Ok : fail(DbStatus::OutOfMemory, "out of memory");
}

}  // namespace database::sqlite
