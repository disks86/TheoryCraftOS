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

// What the databases of a MySQL server hold, from information_schema (and the definitions from SHOW CREATE). Names go into the queries as parameters, or quoted
// where MySQL takes no parameter. Every table of information_schema used here is in MySQL 5.7 and later and in MariaDB 10 and later unless the code says so.
#include "Database/MySql/MySqlConnection.hpp"

namespace database::mysql {

namespace {

constexpr DbObjectKind kObjects[] = {DbObjectKind::Table, DbObjectKind::View, DbObjectKind::Procedure, DbObjectKind::Function, DbObjectKind::Trigger, DbObjectKind::Event,
                                     DbObjectKind::Sequence};   // (Sequence only for MariaDB: last, so that it can be left off)
constexpr DbObjectKind kTableParts[] = {DbObjectKind::Column, DbObjectKind::Key, DbObjectKind::ForeignKey, DbObjectKind::Index, DbObjectKind::Trigger};

bool same_ignoring_case(StringView a, StringView b) {
  if (a.size() != b.size()) return false;
  for (uint64_t i = 0; i < a.size(); ++i) {
    const char x = a[i], y = b[i];
    if ((static_cast<uint32_t>(x - 'A') < 26 ? x + 32 : x) != (static_cast<uint32_t>(y - 'A') < 26 ? y + 32 : y)) return false;
  }
  return true;
}

// The databases that belong to the server.
bool is_system_database(StringView name) {
  static const char* const kOwn[] = {"information_schema", "mysql", "performance_schema", "sys"};
  for (const char* own : kOwn)
    if (same_ignoring_case(name, own)) return true;
  return false;
}

// A cell as text, also where the server calls a column of information_schema binary.
bool read_cell(const TextResultSet& rows, uint64_t row, uint32_t column, String* out) {
  out->clear();
  if (rows.column_type(column) != DbType::Bytes) return out->append(rows.text(row, column));
  ByteBuffer bytes(out->allocator());
  return rows.is_null(row, column) || (rows.get_bytes(row, column, &bytes) && out->append(StringView(bytes.view())));
}

}  // namespace

DbCatalogShape MySqlConnection::catalog_shape() const {
  DbCatalogShape shape;
  shape.databases = true;
  shape.cross_database = true;
  const ArrayView<const DbObjectKind> objects(kObjects);
  shape.objects = mariadb_ && version_number_ >= 100300 ? objects : objects.first(objects.size() - 1);
  shape.table_parts = ArrayView<const DbObjectKind>(kTableParts);
  return shape;
}

DbStatus MySqlConnection::query(StringView sql, ArrayView<const DbParam> params, UniquePointer<TextResultSet>* rows) {
  rows->reset();
  DbStatus s = start_statement();
  if (s != DbStatus::Ok) [[unlikely]] return s;
  Answers answers;
  s = run(sql, params, &answers);
  last_warnings_ = 0;   // (warnings about broken views and the like are not the user's)
  s = finish_statement(s);
  if (s != DbStatus::Ok) return s;
  if (!answers.last) [[unlikely]] return fail(DbStatus::Protocol, "the server gave no answer");
  *rows = util::move(answers.last);
  return DbStatus::Ok;
}

DbStatus MySqlConnection::current_scope(String* database, String* schema) {
  database->clear();
  schema->clear();
  UniquePointer<TextResultSet> rows;
  const DbStatus s = query("SELECT DATABASE()", ArrayView<const DbParam>(), &rows);
  if (s != DbStatus::Ok) [[unlikely]] return s;
  return read_cell(*rows, 0, 0, database) ? DbStatus::Ok : fail(DbStatus::OutOfMemory, "out of memory");
}

DbStatus MySqlConnection::list_objects(DbObjectKind kind, const DbScope& scope, DbObjectList* out) {
  out->clear();
  if (kind == DbObjectKind::Database) return list_databases(out);
  String current(allocator_), schema(allocator_);
  DbScope place = scope;
  if (place.database.empty()) {
    const DbStatus s = current_scope(&current, &schema);
    if (s != DbStatus::Ok) [[unlikely]] return s;
    if (current.empty()) [[unlikely]] return fail(DbStatus::InvalidArgument, "no database is chosen");
    place.database = current.view();
  }
  DbStatus s;
  switch (kind) {
    case DbObjectKind::Table: case DbObjectKind::View: case DbObjectKind::Sequence: s = list_tables(kind, place, out); break;
    case DbObjectKind::Procedure: case DbObjectKind::Function: s = list_routines(kind, place, out); break;
    case DbObjectKind::Trigger: s = list_triggers(place, out); break;
    case DbObjectKind::Event: s = list_events(place, out); break;
    case DbObjectKind::Column: s = list_columns(place, out); break;
    case DbObjectKind::Key: s = list_keys(place, out); break;
    case DbObjectKind::ForeignKey: s = list_foreign_keys(place, out); break;
    case DbObjectKind::Index: s = list_indexes(place, out); break;
    default: return fail(DbStatus::NotSupported, "MySQL has no objects of this kind");
  }
  if (s != DbStatus::Ok) [[unlikely]] {
    out->clear();
    return s;
  }
  const bool system = is_system_database(place.database);
  for (DbObject& object : *out) {
    object.kind = kind;
    object.system = system;
  }
  return DbStatus::Ok;
}

DbStatus MySqlConnection::list_databases(DbObjectList* out) {
  // MariaDB 10.5 and later have comments on databases.
  const bool comments = mariadb_ && version_number_ >= 100500;
  UniquePointer<TextResultSet> rows;
  const DbStatus s = query(comments ? "SELECT SCHEMA_NAME, DEFAULT_COLLATION_NAME, SCHEMA_COMMENT FROM information_schema.SCHEMATA ORDER BY SCHEMA_NAME"
                                    : "SELECT SCHEMA_NAME, DEFAULT_COLLATION_NAME, '' FROM information_schema.SCHEMATA ORDER BY SCHEMA_NAME",
                           ArrayView<const DbParam>(), &rows);
  if (s != DbStatus::Ok) [[unlikely]] return s;
  for (uint64_t row = 0; row < rows->row_count(); ++row) {
    DbObject object(allocator_);
    object.kind = DbObjectKind::Database;
    bool ok = read_cell(*rows, row, 0, &object.name) && read_cell(*rows, row, 1, &object.detail) && read_cell(*rows, row, 2, &object.comment);
    object.system = is_system_database(object.name.view());
    ok = ok && out->push_back(util::move(object));
    if (!ok) [[unlikely]] return fail(DbStatus::OutOfMemory, "out of memory");
  }
  return DbStatus::Ok;
}

DbStatus MySqlConnection::list_tables(DbObjectKind kind, const DbScope& scope, DbObjectList* out) {
  // TABLE_TYPE is 'BASE TABLE', 'VIEW', 'SYSTEM VIEW' (the tables of information_schema) and in MariaDB also 'SEQUENCE' and 'SYSTEM VERSIONED'.
  const char* sql;
  if (kind == DbObjectKind::Table) {
    sql = "SELECT TABLE_NAME, ENGINE, TABLE_COMMENT FROM information_schema.TABLES WHERE TABLE_SCHEMA = ? AND TABLE_TYPE NOT IN ('VIEW', 'SYSTEM VIEW', 'SEQUENCE') ORDER BY TABLE_NAME";
  } else if (kind == DbObjectKind::View) {   // (the comment of a view is always "VIEW")
    sql = "SELECT TABLE_NAME, '', '' FROM information_schema.TABLES WHERE TABLE_SCHEMA = ? AND TABLE_TYPE IN ('VIEW', 'SYSTEM VIEW') ORDER BY TABLE_NAME";
  } else {
    sql = "SELECT TABLE_NAME, '', TABLE_COMMENT FROM information_schema.TABLES WHERE TABLE_SCHEMA = ? AND TABLE_TYPE = 'SEQUENCE' ORDER BY TABLE_NAME";
  }
  const DbParam params[] = {DbParam::from_text(scope.database)};
  UniquePointer<TextResultSet> rows;
  const DbStatus s = query(sql, params, &rows);
  if (s != DbStatus::Ok) [[unlikely]] return s;
  for (uint64_t row = 0; row < rows->row_count(); ++row) {
    DbObject object(allocator_);
    if (!read_cell(*rows, row, 0, &object.name) || !read_cell(*rows, row, 1, &object.detail) || !read_cell(*rows, row, 2, &object.comment) || !out->push_back(util::move(object))) [[unlikely]]
      return fail(DbStatus::OutOfMemory, "out of memory");
  }
  return DbStatus::Ok;
}

DbStatus MySqlConnection::list_routines(DbObjectKind kind, const DbScope& scope, DbObjectList* out) {
  const DbParam params[] = {DbParam::from_text(scope.database), DbParam::from_text(kind == DbObjectKind::Function ? "FUNCTION" : "PROCEDURE")};
  UniquePointer<TextResultSet> rows;
  DbStatus s = query("SELECT ROUTINE_NAME, DTD_IDENTIFIER, ROUTINE_COMMENT FROM information_schema.ROUTINES WHERE ROUTINE_SCHEMA = ? AND ROUTINE_TYPE = ? ORDER BY ROUTINE_NAME", params, &rows);
  if (s != DbStatus::Ok || rows->row_count() == 0) return s;
  UniquePointer<TextResultSet> parameters;
  s = query("SELECT SPECIFIC_NAME, PARAMETER_MODE, PARAMETER_NAME, DTD_IDENTIFIER FROM information_schema.PARAMETERS WHERE SPECIFIC_SCHEMA = ? AND ROUTINE_TYPE = ? "
            "AND ORDINAL_POSITION > 0 ORDER BY SPECIFIC_NAME, ORDINAL_POSITION",
            params, &parameters);
  if (s != DbStatus::Ok) [[unlikely]] return s;
  // "(a int, OUT b varchar(10)) returns int"
  uint64_t next = 0;
  String cell(allocator_);
  for (uint64_t row = 0; row < rows->row_count(); ++row) {
    DbObject object(allocator_);
    bool ok = read_cell(*rows, row, 0, &object.name) && read_cell(*rows, row, 2, &object.comment) && object.detail.push_back('(');
    // Both lists are in the order of the routines' names, so the parameters are usually the next ones; should the server sort them differently they are looked for.
    for (uint64_t searched = 0; ok && searched < parameters->row_count(); ++searched) {
      next = next < parameters->row_count() ? next : 0;
      ok = read_cell(*parameters, next, 0, &cell);
      if (cell.equals(object.name.view())) break;
      ++next;
    }
    const uint64_t first = next;
    for (; ok && next < parameters->row_count(); ++next) {
      ok = read_cell(*parameters, next, 0, &cell);
      if (!ok || !cell.equals(object.name.view())) break;
      ok = (next == first || object.detail.append(", ")) && read_cell(*parameters, next, 1, &cell);
      if (ok && !cell.empty() && !cell.equals("IN")) ok = object.detail.append(cell.view()) && object.detail.push_back(' ');
      ok = ok && read_cell(*parameters, next, 2, &cell) && object.detail.append(cell.view()) && object.detail.push_back(' ');
      ok = ok && read_cell(*parameters, next, 3, &cell) && object.detail.append(cell.view());
    }
    ok = ok && object.detail.push_back(')');
    if (kind == DbObjectKind::Function) ok = ok && read_cell(*rows, row, 1, &cell) && object.detail.append(" returns ") && object.detail.append(cell.view());
    if (!ok || !out->push_back(util::move(object))) [[unlikely]] return fail(DbStatus::OutOfMemory, "out of memory");
  }
  return DbStatus::Ok;
}

DbStatus MySqlConnection::list_triggers(const DbScope& scope, DbObjectList* out) {
  const DbParam params[] = {DbParam::from_text(scope.database), DbParam::from_text(scope.object)};
  const ArrayView<const DbParam> given(params);
  const bool of_table = !scope.object.empty();
  UniquePointer<TextResultSet> rows;
  const DbStatus s = query(of_table ? "SELECT TRIGGER_NAME, ACTION_TIMING, EVENT_MANIPULATION, EVENT_OBJECT_TABLE FROM information_schema.TRIGGERS WHERE TRIGGER_SCHEMA = ? "
                                      "AND EVENT_OBJECT_TABLE = ? ORDER BY TRIGGER_NAME"
                                    : "SELECT TRIGGER_NAME, ACTION_TIMING, EVENT_MANIPULATION, EVENT_OBJECT_TABLE FROM information_schema.TRIGGERS WHERE TRIGGER_SCHEMA = ? "
                                      "ORDER BY TRIGGER_NAME",
                           given.first(of_table ? 2 : 1), &rows);
  if (s != DbStatus::Ok) [[unlikely]] return s;
  String cell(allocator_);
  for (uint64_t row = 0; row < rows->row_count(); ++row) {   // "BEFORE INSERT ON orders"
    DbObject object(allocator_);
    if (!read_cell(*rows, row, 0, &object.name) || !read_cell(*rows, row, 1, &object.detail) || !object.detail.push_back(' ') || !read_cell(*rows, row, 2, &cell) ||
        !object.detail.append(cell.view()) || !object.detail.append(" ON ") || !read_cell(*rows, row, 3, &cell) || !object.detail.append(cell.view()) || !out->push_back(util::move(object))) [[unlikely]]
      return fail(DbStatus::OutOfMemory, "out of memory");
  }
  return DbStatus::Ok;
}

DbStatus MySqlConnection::list_events(const DbScope& scope, DbObjectList* out) {
  const DbParam params[] = {DbParam::from_text(scope.database)};
  UniquePointer<TextResultSet> rows;
  const DbStatus s = query("SELECT EVENT_NAME, EXECUTE_AT, INTERVAL_VALUE, INTERVAL_FIELD, STATUS, EVENT_COMMENT FROM information_schema.EVENTS WHERE EVENT_SCHEMA = ? ORDER BY EVENT_NAME",
                           params, &rows);
  if (s != DbStatus::Ok) [[unlikely]] return s;
  String cell(allocator_);
  for (uint64_t row = 0; row < rows->row_count(); ++row) {   // "every 1 DAY", "at 2030-01-01 00:00:00, disabled"
    DbObject object(allocator_);
    bool ok = read_cell(*rows, row, 0, &object.name) && read_cell(*rows, row, 5, &object.comment);
    if (rows->is_null(row, 2)) {
      ok = ok && object.detail.append("at ") && read_cell(*rows, row, 1, &cell) && object.detail.append(cell.view());
    } else {
      ok = ok && object.detail.append("every ") && read_cell(*rows, row, 2, &cell) && object.detail.append(cell.view()) && object.detail.push_back(' ') &&
           read_cell(*rows, row, 3, &cell) && object.detail.append(cell.view());
    }
    ok = ok && read_cell(*rows, row, 4, &cell);
    if (ok && !cell.equals("ENABLED")) ok = object.detail.append(", disabled");   // (DISABLED, or disabled on a replica)
    if (!ok || !out->push_back(util::move(object))) [[unlikely]] return fail(DbStatus::OutOfMemory, "out of memory");
  }
  return DbStatus::Ok;
}

DbStatus MySqlConnection::list_columns(const DbScope& scope, DbObjectList* out) {
  const DbParam params[] = {DbParam::from_text(scope.database), DbParam::from_text(scope.object)};
  UniquePointer<TextResultSet> rows;
  const DbStatus s = query("SELECT COLUMN_NAME, COLUMN_TYPE, COLUMN_COMMENT, IS_NULLABLE, COLUMN_KEY FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = ? AND TABLE_NAME = ? "
                           "ORDER BY ORDINAL_POSITION",
                           params, &rows);
  if (s != DbStatus::Ok) [[unlikely]] return s;
  String cell(allocator_);
  for (uint64_t row = 0; row < rows->row_count(); ++row) {
    DbObject object(allocator_);
    bool ok = read_cell(*rows, row, 0, &object.name) && read_cell(*rows, row, 1, &object.detail) && read_cell(*rows, row, 2, &object.comment) && read_cell(*rows, row, 3, &cell);
    object.nullable = !cell.equals("NO");
    ok = ok && read_cell(*rows, row, 4, &cell);
    object.primary_key = cell.equals("PRI");
    if (!ok || !out->push_back(util::move(object))) [[unlikely]] return fail(DbStatus::OutOfMemory, "out of memory");
  }
  return DbStatus::Ok;
}

DbStatus MySqlConnection::list_keys(const DbScope& scope, DbObjectList* out) {
  // (The table's name is given for both tables of the join: MySQL 5.7 opens every table of the server otherwise.)
  const DbParam params[] = {DbParam::from_text(scope.database), DbParam::from_text(scope.object), DbParam::from_text(scope.database), DbParam::from_text(scope.object)};
  UniquePointer<TextResultSet> rows;
  const DbStatus s = query("SELECT c.CONSTRAINT_NAME, c.CONSTRAINT_TYPE, k.COLUMN_NAME FROM information_schema.TABLE_CONSTRAINTS c LEFT JOIN information_schema.KEY_COLUMN_USAGE k "
                           "ON k.TABLE_SCHEMA = ? AND k.TABLE_NAME = ? AND k.CONSTRAINT_NAME = c.CONSTRAINT_NAME WHERE c.TABLE_SCHEMA = ? AND c.TABLE_NAME = ? "
                           "AND c.CONSTRAINT_TYPE IN ('PRIMARY KEY', 'UNIQUE', 'CHECK') ORDER BY c.CONSTRAINT_NAME, c.CONSTRAINT_TYPE, k.ORDINAL_POSITION",
                           params, &rows);
  if (s != DbStatus::Ok) [[unlikely]] return s;
  String name(allocator_), type(allocator_), last_type(allocator_), column(allocator_);
  bool checks = false;
  for (uint64_t row = 0; row < rows->row_count(); ++row) {   // a row for every column: "UNIQUE (a, b)"
    if (!read_cell(*rows, row, 0, &name) || !read_cell(*rows, row, 1, &type) || !read_cell(*rows, row, 2, &column)) [[unlikely]] return fail(DbStatus::OutOfMemory, "out of memory");
    const bool again = out->count() && (*out)[out->count() - 1].name.equals(name.view()) && last_type.equals(type.view());
    bool ok = true;
    if (!again) {
      DbObject object(allocator_);
      object.primary_key = type.equals("PRIMARY KEY");
      checks |= type.equals("CHECK");
      ok = object.name.append(name.view()) && object.detail.append(type.view()) && last_type.assign(type.view()) && out->push_back(util::move(object));
    }
    if (ok && !column.empty()) {
      String& detail = (*out)[out->count() - 1].detail;
      if (again) detail.truncate(detail.size() - 1);   // the closing bracket
      ok = detail.append(again ? ", " : " (") && detail.append(column.view()) && detail.push_back(')');
    }
    if (!ok) [[unlikely]] return fail(DbStatus::OutOfMemory, "out of memory");
  }
  return checks ? add_check_clauses(scope, out) : DbStatus::Ok;
}

// What the check constraints in `out` check. Servers that list them have the table (MySQL 8.0.16, MariaDB 10.2.22 and later); in MariaDB their names are unique only
// within a table, which it therefore names.
DbStatus MySqlConnection::add_check_clauses(const DbScope& scope, DbObjectList* out) {
  const DbParam params[] = {DbParam::from_text(scope.database), DbParam::from_text(scope.object)};
  const ArrayView<const DbParam> given(params);
  UniquePointer<TextResultSet> rows;
  const DbStatus s = query(mariadb_ ? "SELECT CONSTRAINT_NAME, CHECK_CLAUSE FROM information_schema.CHECK_CONSTRAINTS WHERE CONSTRAINT_SCHEMA = ? AND TABLE_NAME = ?"
                                    : "SELECT CONSTRAINT_NAME, CHECK_CLAUSE FROM information_schema.CHECK_CONSTRAINTS WHERE CONSTRAINT_SCHEMA = ?",
                           given.first(mariadb_ ? 2 : 1), &rows);
  if (s == DbStatus::Server) {   // (an early MariaDB: the list is right without the clauses)
    error_.clear();
    return DbStatus::Ok;
  }
  if (s != DbStatus::Ok) [[unlikely]] return s;
  String name(allocator_), clause(allocator_);
  for (uint64_t row = 0; row < rows->row_count(); ++row) {
    if (!read_cell(*rows, row, 0, &name) || !read_cell(*rows, row, 1, &clause)) [[unlikely]] return fail(DbStatus::OutOfMemory, "out of memory");
    for (DbObject& object : *out) {
      if (!object.detail.equals("CHECK") || !object.name.equals(name.view())) continue;
      const bool bracketed = !mariadb_ && clause.view().starts_with('(');   // (MySQL writes the brackets, MariaDB does not)
      if (!object.detail.append(bracketed ? " " : " (") || !object.detail.append(clause.view()) || !object.detail.append(bracketed ? "" : ")")) [[unlikely]]
        return fail(DbStatus::OutOfMemory, "out of memory");
      break;
    }
  }
  return DbStatus::Ok;
}

DbStatus MySqlConnection::list_foreign_keys(const DbScope& scope, DbObjectList* out) {
  const DbParam params[] = {DbParam::from_text(scope.database), DbParam::from_text(scope.object)};
  UniquePointer<TextResultSet> rows;
  const DbStatus s = query("SELECT CONSTRAINT_NAME, COLUMN_NAME, REFERENCED_TABLE_SCHEMA, REFERENCED_TABLE_NAME, REFERENCED_COLUMN_NAME FROM information_schema.KEY_COLUMN_USAGE "
                           "WHERE TABLE_SCHEMA = ? AND TABLE_NAME = ? AND REFERENCED_TABLE_NAME IS NOT NULL ORDER BY CONSTRAINT_NAME, ORDINAL_POSITION",
                           params, &rows);
  if (s != DbStatus::Ok) [[unlikely]] return s;
  // "(customer, branch) references customers (id, branch)", with the database of the other table where it is another one.
  String name(allocator_), cell(allocator_), other_columns(allocator_);
  for (uint64_t row = 0; row < rows->row_count();) {
    DbObject object(allocator_);
    bool ok = read_cell(*rows, row, 0, &object.name) && object.detail.push_back('(');
    const uint64_t first = row;
    other_columns.clear();
    for (; ok && row < rows->row_count(); ++row) {
      ok = read_cell(*rows, row, 0, &name);
      if (!ok || !name.equals(object.name.view())) break;
      ok = (row == first || (object.detail.append(", ") && other_columns.append(", "))) && read_cell(*rows, row, 1, &cell) && object.detail.append(cell.view()) &&
           read_cell(*rows, row, 4, &cell) && other_columns.append(cell.view());
    }
    ok = ok && object.detail.append(") references ") && read_cell(*rows, first, 2, &cell);
    if (ok && !same_ignoring_case(cell.view(), scope.database)) ok = object.detail.append(cell.view()) && object.detail.push_back('.');
    ok = ok && read_cell(*rows, first, 3, &cell) && object.detail.append(cell.view()) && object.detail.append(" (") && object.detail.append(other_columns.view()) && object.detail.push_back(')');
    if (!ok || !out->push_back(util::move(object))) [[unlikely]] return fail(DbStatus::OutOfMemory, "out of memory");
  }
  return DbStatus::Ok;
}

DbStatus MySqlConnection::list_indexes(const DbScope& scope, DbObjectList* out) {
  const DbParam params[] = {DbParam::from_text(scope.database), DbParam::from_text(scope.object)};
  // An index over an expression (MySQL 8.0.13 and later) has no column name there.
  const bool expressions = !mariadb_ && version_number_ >= 80013;
  UniquePointer<TextResultSet> rows;
  const DbStatus s = query(expressions ? "SELECT INDEX_NAME, NON_UNIQUE, COLUMN_NAME, SUB_PART, INDEX_TYPE, INDEX_COMMENT, EXPRESSION FROM information_schema.STATISTICS "
                                         "WHERE TABLE_SCHEMA = ? AND TABLE_NAME = ? ORDER BY INDEX_NAME, SEQ_IN_INDEX"
                                       : "SELECT INDEX_NAME, NON_UNIQUE, COLUMN_NAME, SUB_PART, INDEX_TYPE, INDEX_COMMENT FROM information_schema.STATISTICS "
                                         "WHERE TABLE_SCHEMA = ? AND TABLE_NAME = ? ORDER BY INDEX_NAME, SEQ_IN_INDEX",
                           params, &rows);
  if (s != DbStatus::Ok) [[unlikely]] return s;
  String name(allocator_), cell(allocator_);
  for (uint64_t row = 0; row < rows->row_count();) {   // "unique (name, notes(20))", "(body) FULLTEXT"
    DbObject object(allocator_);
    bool ok = read_cell(*rows, row, 0, &object.name) && read_cell(*rows, row, 5, &object.comment) && object.detail.append(rows->text(row, 1).equals("0") ? "unique (" : "(");
    object.primary_key = object.name.equals("PRIMARY");
    const uint64_t first = row;
    for (; ok && row < rows->row_count(); ++row) {
      ok = read_cell(*rows, row, 0, &name);
      if (!ok || !name.equals(object.name.view())) break;
      ok = (row == first || object.detail.append(", ")) && read_cell(*rows, row, expressions && rows->is_null(row, 2) ? 6 : 2, &cell) && object.detail.append(cell.view());
      if (ok && !rows->is_null(row, 3)) ok = object.detail.push_back('(') && object.detail.append(rows->text(row, 3)) && object.detail.push_back(')');
    }
    ok = ok && object.detail.push_back(')') && read_cell(*rows, first, 4, &cell);
    if (ok && !cell.equals("BTREE")) ok = object.detail.push_back(' ') && object.detail.append(cell.view());
    if (!ok || !out->push_back(util::move(object))) [[unlikely]] return fail(DbStatus::OutOfMemory, "out of memory");
  }
  return DbStatus::Ok;
}

DbStatus MySqlConnection::object_definition(DbObjectKind kind, const DbScope& scope, String* out) {
  out->clear();
  const char* what;
  uint32_t column = 1;   // where the answer has the statement
  switch (kind) {
    case DbObjectKind::Database: what = "DATABASE"; break;
    case DbObjectKind::Table: what = "TABLE"; break;
    case DbObjectKind::View: what = "VIEW"; break;
    case DbObjectKind::Sequence: what = "SEQUENCE"; break;
    case DbObjectKind::Procedure: what = "PROCEDURE"; column = 2; break;
    case DbObjectKind::Function: what = "FUNCTION"; column = 2; break;
    case DbObjectKind::Trigger: what = "TRIGGER"; column = 2; break;
    case DbObjectKind::Event: what = "EVENT"; column = 3; break;
    default: return fail(DbStatus::NotSupported, "MySQL has no definition for objects of this kind");
  }
  const StringView name = kind == DbObjectKind::Database && scope.object.empty() ? scope.database : scope.object;
  if (name.empty()) [[unlikely]] return fail(DbStatus::InvalidArgument, "no object is named");
  UniquePointer<TextResultSet> rows;
  DbStatus s = DbStatus::Ok;
  // information_schema's own tables are listed as views, but only SHOW CREATE TABLE knows them.
  for (int attempt = 0; attempt < 2; ++attempt) {
    String sql(allocator_);
    bool ok = sql.append("SHOW CREATE ") && sql.append(what) && sql.push_back(' ');
    if (kind != DbObjectKind::Database && !scope.database.empty()) ok = ok && append_identifier(&sql, SqlDialect::MySql, scope.database) && sql.push_back('.');
    if (!ok || !append_identifier(&sql, SqlDialect::MySql, name)) [[unlikely]] return fail(DbStatus::OutOfMemory, "out of memory");
    s = query(sql.view(), ArrayView<const DbParam>(), &rows);
    if (s != DbStatus::Server || kind != DbObjectKind::View || !is_system_database(scope.database)) break;
    what = "TABLE";
  }
  if (s != DbStatus::Ok) return s;
  if (rows->row_count() == 0 || rows->is_null(0, column)) [[unlikely]] return fail(DbStatus::Server, "the server does not show the definition to this user");
  return read_cell(*rows, 0, column, out) ? DbStatus::Ok : fail(DbStatus::OutOfMemory, "out of memory");
}

}  // namespace database::mysql
