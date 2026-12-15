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

// What there is in SQL Server's databases, from the sys views of each (all that is asked for here is in 2008 R2, except where modern() is checked), and the
// statements that make its objects, put together from the same views.
#include "Database/SqlServer/SqlServerConnection.hpp"

namespace database::sqlserver {

namespace {

constexpr DbObjectKind kObjects[] = {DbObjectKind::Table, DbObjectKind::View, DbObjectKind::Procedure, DbObjectKind::Function, DbObjectKind::Sequence, DbObjectKind::Type};
constexpr DbObjectKind kTableParts[] = {DbObjectKind::Column, DbObjectKind::Key, DbObjectKind::ForeignKey, DbObjectKind::Index, DbObjectKind::Trigger};

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }
bool same_name(StringView a, StringView b) {
  if (a.size() != b.size()) return false;
  for (uint64_t i = 0; i < a.size(); ++i)
    if (lower(a[i]) != lower(b[i])) return false;
  return true;
}

int64_t number(const IResultSet& rows, uint64_t row, uint32_t column) {
  int64_t v = 0;
  (void)rows.get_int(row, column, &v);   // (0 for NULL)
  return v;
}
bool flag(const IResultSet& rows, uint64_t row, uint32_t column) { return number(rows, row, column) != 0; }

// The row behind the ones that, like `row`, have its text in column 0: what belongs to one index or foreign key, a row for each of its columns.
uint64_t group_end(const IResultSet& rows, uint64_t row) {
  const StringView name = rows.text(row, 0);
  while (row < rows.row_count() && rows.text(row, 0).equals(name)) ++row;
  return row;
}

// Text that is put together: remembers whether all of it fitted.
class Text {
 public:
  explicit Text(String* out) : out_(out) {}
  bool ok() const { return ok_; }
  Text& operator<<(StringView text) {
    ok_ = out_->append(text) && ok_;
    return *this;
  }
  Text& operator<<(const char* text) { return *this << StringView(text); }
  Text& operator<<(int64_t v) {
    ok_ = out_->append_int(v) && ok_;
    return *this;
  }
  Text& name(StringView text) {   // [name]
    ok_ = append_identifier(out_, SqlDialect::SqlServer, text) && ok_;
    return *this;
  }
  Text& name(StringView schema, StringView text) { return name(schema) << ".", name(text); }
  // A type from six columns of a query: name, schema, is_user_defined, max_length, precision, scale.
  Text& type(const IResultSet& rows, uint64_t row, uint32_t at, bool quoted) {
    if (!flag(rows, row, at + 2)) ok_ = append_type_name(out_, rows.text(row, at), number(rows, row, at + 3), number(rows, row, at + 4), number(rows, row, at + 5)) && ok_;
    else if (quoted) name(rows.text(row, at + 1), rows.text(row, at));
    else *this << rows.text(row, at + 1) << "." << rows.text(row, at);
    return *this;
  }

 private:
  String* out_;
  bool ok_ = true;
};

// The columns of an indexes query (see Catalog::load_indexes).
enum : uint32_t { kIndexName, kIndexType, kIndexUnique, kIndexPrimary, kIndexConstraint, kIndexFilter, kIndexDisabled, kIndexUnnamed, kIndexColumn, kIndexDescending, kIndexIncluded,
                  kIndexFill, kIndexIgnoresDuplicates, kIndexTypeText, kIndexBuckets };
// The kinds of index: 3 is xml, 4 spatial.
enum : int64_t { kClustered = 1, kNonClustered = 2, kClusteredColumnStore = 5, kColumnStore = 6, kHash = 7 };
// The columns of a foreign keys query.
enum : uint32_t { kForeignName, kForeignSchema, kForeignTable, kForeignColumn, kForeignReferenced, kForeignOnDelete, kForeignOnUpdate, kForeignUnnamed, kForeignDisabled };

// "(a, b DESC)" of the rows [first, end) of an index: its own columns, or the ones it only includes.
void index_columns(Text& out, const IResultSet& rows, uint64_t first, uint64_t end, bool included, bool quoted) {
  const char* separator = "(";
  for (uint64_t r = first; r < end; ++r) {
    if (rows.is_null(r, kIndexColumn) || flag(rows, r, kIndexIncluded) != included) continue;
    out << separator;
    if (quoted) out.name(rows.text(r, kIndexColumn));
    else out << rows.text(r, kIndexColumn);
    if (flag(rows, r, kIndexDescending)) out << " DESC";
    separator = ", ";
  }
  out << (separator[0] == '(' ? "()" : ")");
}
bool includes_columns(const IResultSet& rows, uint64_t first, uint64_t end) { return end > first && flag(rows, end - 1, kIndexIncluded); }   // (those come last)

void index_options(Text& out, const IResultSet& rows, uint64_t row) {
  const char* separator = " WITH (";
  const auto option = [&](const char* text) {
    out << separator << text;
    separator = ", ";
  };
  if (number(rows, row, kIndexType) == kHash) option("BUCKET_COUNT = "), out << number(rows, row, kIndexBuckets);
  if (const int64_t fill = number(rows, row, kIndexFill); fill > 0 && fill < 100) option("FILLFACTOR = "), out << fill;
  if (flag(rows, row, kIndexIgnoresDuplicates)) option("IGNORE_DUP_KEY = ON");
  if (separator[0] == ',') out << ")";
}

// "CONSTRAINT [PK_t] PRIMARY KEY CLUSTERED ([id])"
void key_constraint(Text& out, const IResultSet& rows, uint64_t first, uint64_t end, bool named) {
  if (named && !flag(rows, first, kIndexUnnamed)) (out << "CONSTRAINT ").name(rows.text(first, kIndexName)) << " ";
  const int64_t type = number(rows, first, kIndexType);
  out << (flag(rows, first, kIndexPrimary) ? "PRIMARY KEY" : "UNIQUE") << (type == kClustered ? " CLUSTERED " : type == kHash ? " NONCLUSTERED HASH " : " NONCLUSTERED ");
  index_columns(out, rows, first, end, false, true);
  index_options(out, rows, first);
}

// An index inside of a CREATE TABLE, as memory-optimized tables and table types have them.
void inner_index(Text& out, const IResultSet& rows, uint64_t first, uint64_t end) {
  const int64_t type = number(rows, first, kIndexType);
  (out << "INDEX ").name(rows.text(first, kIndexName)) << (flag(rows, first, kIndexUnique) ? " UNIQUE" : "");
  if (type == kClusteredColumnStore) {
    out << " CLUSTERED COLUMNSTORE";
    return;
  }
  out << (type == kClustered ? " CLUSTERED " : type == kHash ? " HASH " : " NONCLUSTERED ");
  index_columns(out, rows, first, end, false, true);
  index_options(out, rows, first);
}

// A statement for an index that is not a constraint. `table` is the quoted name of what it is on.
void create_index(Text& out, const IResultSet& rows, uint64_t first, uint64_t end, StringView table) {
  const int64_t type = number(rows, first, kIndexType);
  const StringView name = rows.text(first, kIndexName);
  if (type == kClusteredColumnStore) {
    (out << "CREATE CLUSTERED COLUMNSTORE INDEX ").name(name) << " ON " << table;
  } else if (type == kColumnStore) {
    (out << "CREATE NONCLUSTERED COLUMNSTORE INDEX ").name(name) << " ON " << table << " ";
    index_columns(out, rows, first, end, true, true);   // (all of its columns count as included)
  } else if (type == kClustered || type == kNonClustered) {
    out << "CREATE " << (flag(rows, first, kIndexUnique) ? "UNIQUE " : "") << (type == kClustered ? "CLUSTERED" : "NONCLUSTERED") << " INDEX ";
    out.name(name) << " ON " << table << " ";
    index_columns(out, rows, first, end, false, true);
    if (includes_columns(rows, first, end)) index_columns(out << " INCLUDE ", rows, first, end, true, true);
  } else {
    (out << "-- the index ").name(name) << " is of the type " << rows.text(first, kIndexTypeText) << ", which has statements of its own\n";
    return;
  }
  if (!rows.is_null(first, kIndexFilter)) out << " WHERE " << rows.text(first, kIndexFilter);
  if (type == kClustered || type == kNonClustered) index_options(out, rows, first);
  out << ";\n";
  if (flag(rows, first, kIndexDisabled)) (out << "ALTER INDEX ").name(name) << " ON " << table << " DISABLE;\n";
}

// "FOREIGN KEY ([a]) REFERENCES [dbo].[other] ([id]) ON DELETE CASCADE", or, for people, "(a) REFERENCES dbo.other (id) ON DELETE CASCADE".
void foreign_key(Text& out, const IResultSet& rows, uint64_t first, uint64_t end, bool statement) {
  static constexpr const char* kActions[] = {"NO ACTION", "CASCADE", "SET NULL", "SET DEFAULT"};
  if (statement && !flag(rows, first, kForeignUnnamed)) (out << "CONSTRAINT ").name(rows.text(first, kForeignName)) << " ";
  if (statement) out << "FOREIGN KEY ";
  const auto columns = [&](uint32_t which) {
    for (uint64_t r = first; r < end; ++r) {
      out << (r == first ? "(" : ", ");
      if (statement) out.name(rows.text(r, which));
      else out << rows.text(r, which);
    }
    out << ")";
  };
  columns(kForeignColumn);
  out << " REFERENCES ";
  if (statement) out.name(rows.text(first, kForeignSchema), rows.text(first, kForeignTable));
  else out << rows.text(first, kForeignSchema) << "." << rows.text(first, kForeignTable);
  out << " ";
  columns(kForeignReferenced);
  const int64_t on_delete = number(rows, first, kForeignOnDelete), on_update = number(rows, first, kForeignOnUpdate);
  if (on_delete > 0 && on_delete < 4) out << " ON DELETE " << kActions[on_delete];
  if (on_update > 0 && on_update < 4) out << " ON UPDATE " << kActions[on_update];
}

}  // namespace

// One question to the catalog, about one database and schema.
class SqlServerConnection::Catalog {
 public:
  explicit Catalog(SqlServerConnection& connection) : c_(connection), a_(connection.allocator_), prefix_(a_), schema_(a_), sql_(a_) {}

  // Looks where `scope` is. NotSupported for another database where those cannot be looked into.
  DbStatus enter(const DbScope& scope, bool needs_schema) {
    if (!scope.database.empty()) {
      if (!c_.catalog_shape().cross_database && !same_name(scope.database, c_.session_.database.view())) [[unlikely]]
        return c_.refuse(DbStatus::NotSupported, "this server does not let one database look into another: connect to that one");
      if (!append_identifier(&prefix_, SqlDialect::SqlServer, scope.database) || !prefix_.push_back('.')) [[unlikely]] return c_.no_memory();
    }
    database_ = scope.database;
    if (!needs_schema) return DbStatus::Ok;
    if (!scope.schema.empty()) return schema_.assign(scope.schema) ? DbStatus::Ok : c_.no_memory();
    String database(a_);
    return c_.current_scope(&database, &schema_);
  }
  StringView schema() const { return schema_.view(); }

  // Runs a query in which '~' stands for the database ("[shop].").
  DbStatus ask(StringView sql, ArrayView<const DbParam> params, UniquePointer<IResultSet>* rows) {
    sql_.clear();
    for (uint64_t at = 0;;) {
      const uint64_t next = sql.find('~', at);
      const bool more = next != StringView::npos;
      if (!sql_.append(sql.substr(at, (more ? next : sql.size()) - at)) || (more && !sql_.append(prefix_.view()))) [[unlikely]] return c_.no_memory();
      if (!more) break;
      at = next + 1;
    }
    const DbStatus status = c_.execute(sql_.view(), params, rows);
    if (status == DbStatus::Ok && !*rows) [[unlikely]] return c_.no_memory();
    return status;
  }
  // With the schema as the first parameter, and `name` (if it is not empty) as the second.
  DbStatus ask_in_schema(StringView sql, StringView name, UniquePointer<IResultSet>* rows) {
    const DbParam params[] = {DbParam::from_text(schema_.view()), DbParam::from_text(name)};
    return ask(sql, ArrayView<const DbParam>(params, name.empty() ? 1 : 2), rows);
  }
  DbStatus ask_about(StringView sql, int64_t object, UniquePointer<IResultSet>* rows) {
    const DbParam params[] = {DbParam::from_int(object)};
    return ask(sql, ArrayView<const DbParam>(params), rows);
  }

  DbStatus list(DbObjectKind kind, StringView object, DbObjectList* out);
  DbStatus define(DbObjectKind kind, StringView object, String* out);

 private:
  DbStatus find_object(StringView name, int64_t* id);
  DbStatus load_indexes(int64_t object, UniquePointer<IResultSet>* rows);
  DbStatus load_foreign_keys(int64_t object, UniquePointer<IResultSet>* rows);
  DbStatus load_checks(int64_t object, UniquePointer<IResultSet>* rows) {
    return ask_about("SELECT k.name, k.definition, k.is_system_named, k.is_disabled FROM ~sys.check_constraints k WHERE k.parent_object_id = ? ORDER BY k.name", object, rows);
  }
  DbObject* add(DbObjectList* out, DbObjectKind kind, StringView name);
  DbStatus list_parts(DbObjectKind kind, StringView table, DbObjectList* out);
  DbStatus list_triggers(StringView table, DbObjectList* out);

  DbStatus missing() { return c_.refuse(DbStatus::InvalidArgument, "there is no such object, or you may not see it"); }
  DbStatus define_module(StringView name, String* out);
  DbStatus define_table(StringView name, String* out);
  DbStatus define_type(StringView name, String* out);
  DbStatus define_sequence(StringView name, String* out);
  DbStatus define_constraint(StringView name, String* out);
  DbStatus define_indexes(StringView name, String* out);
  DbStatus write_columns(Text& out, int64_t object);
  DbStatus finish(const Text& text) { return text.ok() ? DbStatus::Ok : c_.no_memory(); }

  SqlServerConnection& c_;
  allocators::IAllocator& a_;
  StringView database_;
  String prefix_, schema_, sql_;
};

DbObject* SqlServerConnection::Catalog::add(DbObjectList* out, DbObjectKind kind, StringView name) {
  DbObject object(a_);
  object.kind = kind;
  if (!object.name.assign(name) || !out->push_back(util::move(object))) [[unlikely]] return nullptr;
  return &(*out)[out->count() - 1];
}

DbStatus SqlServerConnection::Catalog::find_object(StringView name, int64_t* id) {
  *id = 0;
  UniquePointer<IResultSet> rows;
  const DbStatus status = ask_in_schema("SELECT o.object_id FROM ~sys.all_objects o JOIN ~sys.schemas s ON s.schema_id = o.schema_id WHERE s.name = ? AND o.name = ?", name, &rows);
  if (status == DbStatus::Ok && rows->row_count()) *id = number(*rows, 0, 0);
  return status;
}

DbStatus SqlServerConnection::Catalog::load_indexes(int64_t object, UniquePointer<IResultSet>* rows) {
  const bool hash = c_.modern();
  String sql(a_);
  if (!sql.append("SELECT i.name, i.type, i.is_unique, i.is_primary_key, i.is_unique_constraint, i.filter_definition, i.is_disabled, k.is_system_named, c.name, ic.is_descending_key, "
                  "ic.is_included_column, i.fill_factor, i.ignore_dup_key, i.type_desc, ") ||
      !sql.append(hash ? "h.bucket_count" : "0") ||
      !sql.append(" FROM ~sys.indexes i "
                  "LEFT JOIN ~sys.index_columns ic ON ic.object_id = i.object_id AND ic.index_id = i.index_id AND (ic.key_ordinal > 0 OR ic.is_included_column = 1) "
                  "LEFT JOIN ~sys.all_columns c ON c.object_id = ic.object_id AND c.column_id = ic.column_id "
                  "LEFT JOIN ~sys.key_constraints k ON k.parent_object_id = i.object_id AND k.unique_index_id = i.index_id ") ||
      !sql.append(hash ? "LEFT JOIN ~sys.hash_indexes h ON h.object_id = i.object_id AND h.index_id = i.index_id " : "") ||
      !sql.append("WHERE i.object_id = ? AND i.type > 0 AND i.is_hypothetical = 0 ORDER BY i.index_id, ic.is_included_column, ic.key_ordinal, ic.index_column_id")) [[unlikely]]
    return c_.no_memory();
  return ask_about(sql.view(), object, rows);
}

DbStatus SqlServerConnection::Catalog::load_foreign_keys(int64_t object, UniquePointer<IResultSet>* rows) {
  return ask_about(
      "SELECT f.name, s.name, o.name, pc.name, rc.name, f.delete_referential_action, f.update_referential_action, f.is_system_named, f.is_disabled FROM ~sys.foreign_keys f "
      "JOIN ~sys.foreign_key_columns k ON k.constraint_object_id = f.object_id JOIN ~sys.all_objects o ON o.object_id = f.referenced_object_id "
      "JOIN ~sys.schemas s ON s.schema_id = o.schema_id JOIN ~sys.all_columns pc ON pc.object_id = k.parent_object_id AND pc.column_id = k.parent_column_id "
      "JOIN ~sys.all_columns rc ON rc.object_id = k.referenced_object_id AND rc.column_id = k.referenced_column_id "
      "WHERE f.parent_object_id = ? ORDER BY f.name, k.constraint_column_id",
      object, rows);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Lists

DbStatus SqlServerConnection::Catalog::list(DbObjectKind kind, StringView object, DbObjectList* out) {
  // Each of these gives: name, detail, comment, whether it is the server's own.
  StringView sql;
  bool in_schema = true;
  switch (kind) {
    case DbObjectKind::Database:
      in_schema = false;
      sql = "SELECT d.name, CASE WHEN d.state <> 0 THEN LOWER(d.state_desc) WHEN HAS_DBACCESS(d.name) = 0 THEN N'no access' ELSE N'' END, NULL, "
            "CASE WHEN d.name IN (N'master', N'tempdb', N'model', N'msdb') OR d.is_distributor = 1 THEN 1 ELSE 0 END FROM sys.databases d ORDER BY d.name";
      break;
    case DbObjectKind::Schema:   // (16384 and up: the schemas of the fixed roles, db_owner and so on)
      in_schema = false;
      sql = "SELECT s.name, N'', CAST(p.value AS nvarchar(4000)), CASE WHEN s.schema_id >= 16384 OR s.name IN (N'sys', N'INFORMATION_SCHEMA', N'guest') THEN 1 ELSE 0 END FROM ~sys.schemas s "
            "LEFT JOIN ~sys.extended_properties p ON p.class = 3 AND p.major_id = s.schema_id AND p.minor_id = 0 AND p.name = N'MS_Description' ORDER BY s.name";
      break;
#define TCOS_OBJECTS_OF(types, detail)                                                                                                                                \
  "SELECT o.name, " detail ", CAST(p.value AS nvarchar(4000)), o.is_ms_shipped FROM ~sys.all_objects o JOIN ~sys.schemas s ON s.schema_id = o.schema_id "            \
  "LEFT JOIN ~sys.extended_properties p ON p.class = 1 AND p.major_id = o.object_id AND p.minor_id = 0 AND p.name = N'MS_Description' WHERE s.name = ? AND o.type IN (" types \
  ") ORDER BY o.name"
    case DbObjectKind::Table: sql = TCOS_OBJECTS_OF("'U'", "N''"); break;
    case DbObjectKind::View: sql = TCOS_OBJECTS_OF("'V'", "N''"); break;
    case DbObjectKind::Procedure: sql = TCOS_OBJECTS_OF("'P', 'PC', 'X', 'RF'", "CASE o.type WHEN 'PC' THEN N'CLR' WHEN 'X' THEN N'extended' ELSE N'' END"); break;
    case DbObjectKind::Function:
      sql = TCOS_OBJECTS_OF("'FN', 'IF', 'TF', 'FS', 'FT', 'AF'",
                            "CASE o.type WHEN 'FN' THEN N'scalar' WHEN 'IF' THEN N'inline table' WHEN 'TF' THEN N'table' WHEN 'FS' THEN N'scalar, CLR' WHEN 'FT' THEN N'table, CLR' ELSE N'aggregate, CLR' END");
      break;
#undef TCOS_OBJECTS_OF
    case DbObjectKind::Sequence:
      if (!c_.azure_ && c_.session_.major < 11) return DbStatus::Ok;   // (they came with SQL Server 2012)
      sql = "SELECT q.name, CASE WHEN t.name IN ('decimal', 'numeric') THEN t.name + N'(' + CAST(q.precision AS nvarchar(3)) + N',0)' ELSE t.name END, CAST(p.value AS nvarchar(4000)), q.is_ms_shipped "
            "FROM ~sys.sequences q JOIN ~sys.schemas s ON s.schema_id = q.schema_id JOIN ~sys.types t ON t.user_type_id = q.user_type_id "
            "LEFT JOIN ~sys.extended_properties p ON p.class = 1 AND p.major_id = q.object_id AND p.minor_id = 0 AND p.name = N'MS_Description' WHERE s.name = ? ORDER BY q.name";
      break;
    case DbObjectKind::Type: {   // (the type behind an alias takes its size from the alias)
      UniquePointer<IResultSet> rows;
      const DbStatus status = ask_in_schema(
          "SELECT t.name, b.name, N'', 0, t.max_length, t.precision, t.scale, t.is_table_type, CAST(p.value AS nvarchar(4000)) FROM ~sys.types t JOIN ~sys.schemas s ON s.schema_id = t.schema_id "
          "LEFT JOIN ~sys.types b ON b.user_type_id = t.system_type_id LEFT JOIN ~sys.extended_properties p ON p.class = 6 AND p.major_id = t.user_type_id AND p.minor_id = 0 "
          "AND p.name = N'MS_Description' WHERE t.is_user_defined = 1 AND s.name = ? ORDER BY t.name",
          StringView(), &rows);
      if (status != DbStatus::Ok) [[unlikely]] return status;
      for (uint64_t r = 0; r < rows->row_count(); ++r) {
        DbObject* o = add(out, kind, rows->text(r, 0));
        if (!o || !o->comment.assign(rows->text(r, 8))) [[unlikely]] return c_.no_memory();
        Text detail(&o->detail);
        if (flag(*rows, r, 7)) detail << "table";
        else if (rows->is_null(r, 1)) detail << "CLR";
        else detail.type(*rows, r, 1, false);
        if (!detail.ok()) [[unlikely]] return c_.no_memory();
      }
      return DbStatus::Ok;
    }
    case DbObjectKind::Column: case DbObjectKind::Key: case DbObjectKind::ForeignKey: case DbObjectKind::Index: return list_parts(kind, object, out);
    case DbObjectKind::Trigger: return list_triggers(object, out);
    default: return c_.refuse(DbStatus::NotSupported, "SQL Server has no such objects");
  }
  UniquePointer<IResultSet> rows;
  const DbStatus status = in_schema ? ask_in_schema(sql, StringView(), &rows) : ask(sql, ArrayView<const DbParam>(), &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  for (uint64_t r = 0; r < rows->row_count(); ++r) {
    DbObject* o = add(out, kind, rows->text(r, 0));
    if (!o || !o->detail.assign(rows->text(r, 1)) || !o->comment.assign(rows->text(r, 2))) [[unlikely]] return c_.no_memory();
    o->system = flag(*rows, r, 3);
  }
  return DbStatus::Ok;
}

DbStatus SqlServerConnection::Catalog::list_parts(DbObjectKind kind, StringView table, DbObjectList* out) {
  if (table.empty()) [[unlikely]] return c_.refuse(DbStatus::InvalidArgument, "of which table?");
  int64_t id = 0;
  UniquePointer<IResultSet> rows;
  DbStatus status = find_object(table, &id);
  if (status != DbStatus::Ok || id == 0) return status;   // (nothing has no parts)
  if (kind == DbObjectKind::Column) {
    status = ask_about(
        "SELECT c.name, t.name, s.name, t.is_user_defined, c.max_length, c.precision, c.scale, c.is_nullable, CASE WHEN EXISTS (SELECT 1 FROM ~sys.index_columns ic JOIN ~sys.indexes i "
        "ON i.object_id = ic.object_id AND i.index_id = ic.index_id WHERE i.is_primary_key = 1 AND ic.key_ordinal > 0 AND ic.object_id = c.object_id AND ic.column_id = c.column_id) THEN 1 ELSE 0 END, "
        "CAST(p.value AS nvarchar(4000)) FROM ~sys.all_columns c JOIN ~sys.types t ON t.user_type_id = c.user_type_id JOIN ~sys.schemas s ON s.schema_id = t.schema_id "
        "LEFT JOIN ~sys.extended_properties p ON p.class = 1 AND p.major_id = c.object_id AND p.minor_id = c.column_id AND p.name = N'MS_Description' WHERE c.object_id = ? ORDER BY c.column_id",
        id, &rows);
    if (status != DbStatus::Ok) [[unlikely]] return status;
    for (uint64_t r = 0; r < rows->row_count(); ++r) {
      DbObject* o = add(out, kind, rows->text(r, 0));
      if (!o || !Text(&o->detail).type(*rows, r, 1, false).ok() || !o->comment.assign(rows->text(r, 9))) [[unlikely]] return c_.no_memory();
      o->nullable = flag(*rows, r, 7);
      o->primary_key = flag(*rows, r, 8);
    }
    return DbStatus::Ok;
  }
  if (kind == DbObjectKind::ForeignKey) {
    status = load_foreign_keys(id, &rows);
    if (status != DbStatus::Ok) [[unlikely]] return status;
    for (uint64_t r = 0; r < rows->row_count();) {
      const uint64_t end = group_end(*rows, r);
      DbObject* o = add(out, kind, rows->text(r, kForeignName));
      if (!o) [[unlikely]] return c_.no_memory();
      Text detail(&o->detail);
      foreign_key(detail, *rows, r, end, false);
      if (flag(*rows, r, kForeignDisabled)) detail << " (disabled)";
      if (!detail.ok()) [[unlikely]] return c_.no_memory();
      r = end;
    }
    return DbStatus::Ok;
  }
  // Keys and unique constraints are indexes as well. They are listed as what they were made as.
  status = load_indexes(id, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  for (uint64_t r = 0; r < rows->row_count();) {
    const uint64_t first = r, end = r = group_end(*rows, r);
    const bool primary = flag(*rows, first, kIndexPrimary), constraint = primary || flag(*rows, first, kIndexConstraint);
    if (constraint != (kind == DbObjectKind::Key)) continue;
    DbObject* o = add(out, kind, rows->text(first, kIndexName));
    if (!o) [[unlikely]] return c_.no_memory();
    Text detail(&o->detail);
    if (constraint) {
      detail << (primary ? "PRIMARY KEY " : "UNIQUE ");
      index_columns(detail, *rows, first, end, false, false);
    } else {
      const int64_t type = number(*rows, first, kIndexType);
      const bool store = type == kColumnStore || type == kClusteredColumnStore;
      if (flag(*rows, first, kIndexUnique)) detail << "unique ";
      if (type == kClustered || type == kClusteredColumnStore) detail << "clustered ";
      if (store) detail << "columnstore ";
      else if (type > kNonClustered) (detail << rows->text(first, kIndexTypeText)) << " ";
      if (type != kClusteredColumnStore) index_columns(detail, *rows, first, end, type == kColumnStore, false);
      if (!store && includes_columns(*rows, first, end)) index_columns(detail << " include ", *rows, first, end, true, false);
      if (!rows->is_null(first, kIndexFilter)) detail << " where " << rows->text(first, kIndexFilter);
      if (flag(*rows, first, kIndexDisabled)) detail << " (disabled)";
    }
    if (!detail.ok()) [[unlikely]] return c_.no_memory();
  }
  if (kind != DbObjectKind::Key) return DbStatus::Ok;
  status = load_checks(id, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  for (uint64_t r = 0; r < rows->row_count(); ++r) {
    DbObject* o = add(out, kind, rows->text(r, 0));
    if (!o || !(Text(&o->detail) << "CHECK " << rows->text(r, 1) << (flag(*rows, r, 3) ? " (disabled)" : "")).ok()) [[unlikely]] return c_.no_memory();
  }
  return DbStatus::Ok;
}

// The triggers of one table, or of all tables and views in the schema.
DbStatus SqlServerConnection::Catalog::list_triggers(StringView table, DbObjectList* out) {
  String sql(a_);
  if (!sql.append("SELECT t.name, t.is_instead_of_trigger, t.is_disabled, e.type_desc, CAST(p.value AS nvarchar(4000)), t.is_ms_shipped FROM ~sys.triggers t "
                  "JOIN ~sys.all_objects o ON o.object_id = t.parent_id JOIN ~sys.schemas s ON s.schema_id = o.schema_id LEFT JOIN ~sys.trigger_events e ON e.object_id = t.object_id "
                  "LEFT JOIN ~sys.extended_properties p ON p.class = 1 AND p.major_id = t.object_id AND p.minor_id = 0 AND p.name = N'MS_Description' WHERE s.name = ?") ||
      (!table.empty() && !sql.append(" AND o.name = ?")) || !sql.append(" ORDER BY t.name, e.type")) [[unlikely]]
    return c_.no_memory();
  UniquePointer<IResultSet> rows;
  const DbStatus status = ask_in_schema(sql.view(), table, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  for (uint64_t r = 0; r < rows->row_count();) {
    DbObject* o = add(out, DbObjectKind::Trigger, rows->text(r, 0));
    if (!o || !o->comment.assign(rows->text(r, 4))) [[unlikely]] return c_.no_memory();
    o->system = flag(*rows, r, 5);
    Text detail(&o->detail);
    detail << (flag(*rows, r, 1) ? "INSTEAD OF" : "AFTER");
    const bool disabled = flag(*rows, r, 2);
    const uint64_t first = r, end = group_end(*rows, r);
    for (; r < end; ++r) detail << (r == first ? " " : ", ") << rows->text(r, 3);
    if (disabled) detail << " (disabled)";
    if (!detail.ok()) [[unlikely]] return c_.no_memory();
  }
  return DbStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Definitions

DbStatus SqlServerConnection::Catalog::define(DbObjectKind kind, StringView object, String* out) {
  if (object.empty()) [[unlikely]] return c_.refuse(DbStatus::InvalidArgument, "of which object?");
  switch (kind) {
    case DbObjectKind::View: case DbObjectKind::Procedure: case DbObjectKind::Function: case DbObjectKind::Trigger: return define_module(object, out);
    case DbObjectKind::Table: return define_table(object, out);
    case DbObjectKind::Type: return define_type(object, out);
    case DbObjectKind::Sequence: return define_sequence(object, out);
    case DbObjectKind::Key: case DbObjectKind::ForeignKey: return define_constraint(object, out);
    case DbObjectKind::Index: return define_indexes(object, out);
    case DbObjectKind::Schema:
    case DbObjectKind::Database: {
      const bool schema = kind == DbObjectKind::Schema;
      const DbParam params[] = {DbParam::from_text(object)};
      UniquePointer<IResultSet> rows;
      const DbStatus status = ask(schema ? "SELECT s.name, u.name FROM ~sys.schemas s JOIN ~sys.database_principals u ON u.principal_id = s.principal_id WHERE s.name = ?"
                                         : "SELECT d.name, d.collation_name FROM sys.databases d WHERE d.name = ?",
                                  ArrayView<const DbParam>(params), &rows);
      if (status != DbStatus::Ok) [[unlikely]] return status;
      if (rows->row_count() == 0) [[unlikely]] return missing();
      Text text(out);
      (text << (schema ? "CREATE SCHEMA " : "CREATE DATABASE ")).name(rows->text(0, 0));
      if (schema) (text << " AUTHORIZATION ").name(rows->text(0, 1));
      else if (!rows->is_null(0, 1)) text << " COLLATE " << rows->text(0, 1);
      text << ";\n";
      return finish(text);
    }
    default: return c_.refuse(DbStatus::NotSupported, "there is no statement that makes only this");
  }
}

DbStatus SqlServerConnection::Catalog::define_module(StringView name, String* out) {
  UniquePointer<IResultSet> rows;
  const DbStatus status = ask_in_schema(
      "SELECT m.definition FROM ~sys.all_objects o JOIN ~sys.schemas s ON s.schema_id = o.schema_id LEFT JOIN ~sys.all_sql_modules m ON m.object_id = o.object_id "
      "WHERE s.name = ? AND o.name = ?",
      name, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  if (rows->row_count() == 0) [[unlikely]] return missing();
  if (rows->is_null(0, 0)) [[unlikely]] return c_.refuse(DbStatus::NotSupported, "the server does not show the text of this object: it is encrypted, not written in SQL, or you have no right to see it");
  return out->append(rows->text(0, 0)) ? DbStatus::Ok : c_.no_memory();
}

// The columns of a table or table type, one to a line, without a comma behind the last.
DbStatus SqlServerConnection::Catalog::write_columns(Text& out, int64_t object) {
  enum : uint32_t { kName, kType, kNullable = 7, kSeed, kIncrement, kComputed, kPersisted, kDefaultName, kDefault, kDefaultUnnamed, kCollation, kUsualCollation, kRowGuid, kSparse, kFileStream,
                    kXmlSchema, kXmlName, kXmlDocument, kGenerated, kHidden };
  String sql(a_);
  if (!sql.append("SELECT c.name, t.name, s.name, t.is_user_defined, c.max_length, c.precision, c.scale, c.is_nullable, CAST(i.seed_value AS nvarchar(50)), CAST(i.increment_value AS nvarchar(50)), "
                  "k.definition, k.is_persisted, d.name, d.definition, d.is_system_named, c.collation_name, CAST(DATABASEPROPERTYEX(ISNULL(?, DB_NAME()), 'Collation') AS nvarchar(128)), c.is_rowguidcol, "
                  "c.is_sparse, c.is_filestream, xs.name, x.name, c.is_xml_document, ") ||
      !sql.append(c_.modern() ? "c.generated_always_type, c.is_hidden" : "0, 0") ||
      !sql.append(" FROM ~sys.columns c JOIN ~sys.types t ON t.user_type_id = c.user_type_id JOIN ~sys.schemas s ON s.schema_id = t.schema_id "
                  "LEFT JOIN ~sys.identity_columns i ON i.object_id = c.object_id AND i.column_id = c.column_id LEFT JOIN ~sys.computed_columns k ON k.object_id = c.object_id AND k.column_id = c.column_id "
                  "LEFT JOIN ~sys.default_constraints d ON d.object_id = c.default_object_id LEFT JOIN ~sys.xml_schema_collections x ON x.xml_collection_id = c.xml_collection_id AND c.xml_collection_id <> 0 "
                  "LEFT JOIN ~sys.schemas xs ON xs.schema_id = x.schema_id WHERE c.object_id = ? ORDER BY c.column_id")) [[unlikely]]
    return c_.no_memory();
  const DbParam params[] = {database_.empty() ? DbParam::null() : DbParam::from_text(database_), DbParam::from_int(object)};
  UniquePointer<IResultSet> rows;
  const DbStatus status = ask(sql.view(), ArrayView<const DbParam>(params), &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  for (uint64_t r = 0; r < rows->row_count(); ++r) {
    (out << (r ? ",\n    " : "    ")).name(rows->text(r, kName)) << " ";
    if (!rows->is_null(r, kComputed)) {
      out << "AS " << rows->text(r, kComputed);
      if (flag(*rows, r, kPersisted)) out << " PERSISTED" << (flag(*rows, r, kNullable) ? "" : " NOT NULL");
      continue;
    }
    out.type(*rows, r, kType, true);
    if (!rows->is_null(r, kXmlName)) (out << (flag(*rows, r, kXmlDocument) ? "(DOCUMENT " : "(")).name(rows->text(r, kXmlSchema), rows->text(r, kXmlName)) << ")";
    if (flag(*rows, r, kFileStream)) out << " FILESTREAM";
    if (!rows->is_null(r, kCollation) && !flag(*rows, r, kType + 2) && !rows->text(r, kCollation).equals(rows->text(r, kUsualCollation))) out << " COLLATE " << rows->text(r, kCollation);
    if (flag(*rows, r, kSparse)) out << " SPARSE";
    if (!rows->is_null(r, kSeed)) out << " IDENTITY(" << rows->text(r, kSeed) << "," << rows->text(r, kIncrement) << ")";
    const int64_t generated = number(*rows, r, kGenerated);
    if (generated == 1 || generated == 2) out << " GENERATED ALWAYS AS ROW " << (generated == 1 ? "START" : "END") << (flag(*rows, r, kHidden) ? " HIDDEN" : "");
    if (flag(*rows, r, kRowGuid)) out << " ROWGUIDCOL";
    out << (flag(*rows, r, kNullable) ? " NULL" : " NOT NULL");
    if (rows->is_null(r, kDefault)) continue;
    if (!flag(*rows, r, kDefaultUnnamed)) (out << " CONSTRAINT ").name(rows->text(r, kDefaultName));
    out << " DEFAULT " << rows->text(r, kDefault);
  }
  return DbStatus::Ok;
}

DbStatus SqlServerConnection::Catalog::define_table(StringView name, String* out) {
  int64_t id = 0;
  DbStatus status = find_object(name, &id);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  if (id == 0) [[unlikely]] return missing();
  String table(a_);
  if (!Text(&table).name(schema_.view(), name).ok()) [[unlikely]] return c_.no_memory();
  UniquePointer<IResultSet> special, indexes, checks, foreign;
  if (c_.modern()) {
    status = ask_about(
        "SELECT t.temporal_type, hs.name, h.name, sc.name, ec.name, t.is_memory_optimized, t.durability FROM ~sys.tables t LEFT JOIN ~sys.periods p ON p.object_id = t.object_id "
        "LEFT JOIN ~sys.columns sc ON sc.object_id = p.object_id AND sc.column_id = p.start_column_id LEFT JOIN ~sys.columns ec ON ec.object_id = p.object_id AND ec.column_id = p.end_column_id "
        "LEFT JOIN ~sys.all_objects h ON h.object_id = t.history_table_id LEFT JOIN ~sys.schemas hs ON hs.schema_id = h.schema_id WHERE t.object_id = ?",
        id, &special);
    if (status != DbStatus::Ok) [[unlikely]] return status;
  }
  const bool has_special = special && special->row_count();
  const bool in_memory = has_special && flag(*special, 0, 5);

  Text text(out);
  text << "CREATE TABLE " << table.view() << " (\n";
  status = write_columns(text, id);
  if (status == DbStatus::Ok) status = load_indexes(id, &indexes);
  if (status == DbStatus::Ok) status = load_checks(id, &checks);
  if (status == DbStatus::Ok) status = load_foreign_keys(id, &foreign);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  if (has_special && !special->is_null(0, 3)) (((text << ",\n    PERIOD FOR SYSTEM_TIME (").name(special->text(0, 3))) << ", ").name(special->text(0, 4)) << ")";
  for (uint64_t r = 0; r < indexes->row_count();) {
    const uint64_t first = r, end = r = group_end(*indexes, r);
    const bool constraint = flag(*indexes, first, kIndexPrimary) || flag(*indexes, first, kIndexConstraint);
    if (constraint) key_constraint(text << ",\n    ", *indexes, first, end, true);
    else if (in_memory) inner_index(text << ",\n    ", *indexes, first, end);
  }
  for (uint64_t r = 0; r < checks->row_count(); ++r) {
    text << ",\n    ";
    if (!flag(*checks, r, 2)) (text << "CONSTRAINT ").name(checks->text(r, 0)) << " ";
    text << "CHECK " << checks->text(r, 1);
  }
  for (uint64_t r = 0; r < foreign->row_count();) {
    const uint64_t end = group_end(*foreign, r);
    foreign_key(text << ",\n    ", *foreign, r, end, true);
    r = end;
  }
  text << "\n)";
  const bool versioned = has_special && number(*special, 0, 0) == 2 && !special->is_null(0, 2);
  if (versioned) ((text << " WITH (SYSTEM_VERSIONING = ON (HISTORY_TABLE = ").name(special->text(0, 1), special->text(0, 2))) << ")";
  if (in_memory) text << (versioned ? ", " : " WITH (") << "MEMORY_OPTIMIZED = ON, DURABILITY = " << (flag(*special, 0, 6) ? "SCHEMA_ONLY" : "SCHEMA_AND_DATA");
  text << (versioned || in_memory ? ");\n" : ";\n");

  for (uint64_t r = 0; r < indexes->row_count();) {
    const uint64_t first = r, end = r = group_end(*indexes, r);
    if (!in_memory && !flag(*indexes, first, kIndexPrimary) && !flag(*indexes, first, kIndexConstraint)) create_index(text, *indexes, first, end, table.view());
  }
  for (uint64_t r = 0; r < checks->row_count(); ++r)
    if (flag(*checks, r, 3)) ((text << "ALTER TABLE " << table.view()) << " NOCHECK CONSTRAINT ").name(checks->text(r, 0)) << ";\n";
  for (uint64_t r = 0; r < foreign->row_count(); r = group_end(*foreign, r))
    if (flag(*foreign, r, kForeignDisabled)) ((text << "ALTER TABLE " << table.view()) << " NOCHECK CONSTRAINT ").name(foreign->text(r, kForeignName)) << ";\n";
  return finish(text);
}

DbStatus SqlServerConnection::Catalog::define_type(StringView name, String* out) {
  UniquePointer<IResultSet> rows;
  DbStatus status = ask_in_schema(
      "SELECT b.name, N'', 0, t.max_length, t.precision, t.scale, t.is_nullable, tt.type_table_object_id, a.name, g.assembly_class FROM ~sys.types t JOIN ~sys.schemas s ON s.schema_id = t.schema_id "
      "LEFT JOIN ~sys.types b ON b.user_type_id = t.system_type_id LEFT JOIN ~sys.table_types tt ON tt.user_type_id = t.user_type_id LEFT JOIN ~sys.assembly_types g ON g.user_type_id = t.user_type_id "
      "LEFT JOIN ~sys.assemblies a ON a.assembly_id = g.assembly_id WHERE t.is_user_defined = 1 AND s.name = ? AND t.name = ?",
      name, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  if (rows->row_count() == 0) [[unlikely]] return missing();
  Text text(out);
  (text << "CREATE TYPE ").name(schema_.view(), name);
  if (!rows->is_null(0, 8)) {
    (text << " EXTERNAL NAME ").name(rows->text(0, 8), rows->text(0, 9)) << ";\n";
    return finish(text);
  }
  if (rows->is_null(0, 7)) {
    (text << " FROM ").type(*rows, 0, 0, true) << (flag(*rows, 0, 6) ? " NULL;\n" : " NOT NULL;\n");
    return finish(text);
  }
  // A table type: like a table, but nothing in it has a name.
  const int64_t id = number(*rows, 0, 7);
  text << " AS TABLE (\n";
  UniquePointer<IResultSet> indexes, checks;
  status = write_columns(text, id);
  if (status == DbStatus::Ok) status = load_indexes(id, &indexes);
  if (status == DbStatus::Ok) status = load_checks(id, &checks);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  for (uint64_t r = 0; r < indexes->row_count();) {
    const uint64_t first = r, end = r = group_end(*indexes, r);
    text << ",\n    ";
    if (flag(*indexes, first, kIndexPrimary) || flag(*indexes, first, kIndexConstraint)) key_constraint(text, *indexes, first, end, false);
    else inner_index(text, *indexes, first, end);
  }
  for (uint64_t r = 0; r < checks->row_count(); ++r) text << ",\n    CHECK " << checks->text(r, 1);
  text << "\n);\n";
  return finish(text);
}

DbStatus SqlServerConnection::Catalog::define_sequence(StringView name, String* out) {
  if (!c_.azure_ && c_.session_.major < 11) return missing();
  UniquePointer<IResultSet> rows;
  const DbStatus status = ask_in_schema(
      "SELECT t.name, ts.name, t.is_user_defined, t.max_length, q.precision, q.scale, CAST(q.start_value AS nvarchar(50)), CAST(q.increment AS nvarchar(50)), CAST(q.minimum_value AS nvarchar(50)), "
      "CAST(q.maximum_value AS nvarchar(50)), q.is_cycling, q.is_cached, q.cache_size FROM ~sys.sequences q JOIN ~sys.schemas s ON s.schema_id = q.schema_id "
      "JOIN ~sys.types t ON t.user_type_id = q.user_type_id JOIN ~sys.schemas ts ON ts.schema_id = t.schema_id WHERE s.name = ? AND q.name = ?",
      name, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  if (rows->row_count() == 0) [[unlikely]] return missing();
  Text text(out);
  ((text << "CREATE SEQUENCE ").name(schema_.view(), name) << " AS ").type(*rows, 0, 0, true);
  text << " START WITH " << rows->text(0, 6) << " INCREMENT BY " << rows->text(0, 7) << " MINVALUE " << rows->text(0, 8) << " MAXVALUE " << rows->text(0, 9)
       << (flag(*rows, 0, 10) ? " CYCLE" : " NO CYCLE");
  if (!flag(*rows, 0, 11)) text << " NO CACHE";
  else if (!rows->is_null(0, 12)) text << " CACHE " << rows->text(0, 12);
  text << ";\n";
  return finish(text);
}

// A key, unique or check constraint or a foreign key: ALTER TABLE ... ADD.
DbStatus SqlServerConnection::Catalog::define_constraint(StringView name, String* out) {
  UniquePointer<IResultSet> rows;
  DbStatus status = ask_in_schema(
      "SELECT o.parent_object_id, RTRIM(o.type), t.name FROM ~sys.all_objects o JOIN ~sys.schemas s ON s.schema_id = o.schema_id JOIN ~sys.all_objects t ON t.object_id = o.parent_object_id "
      "WHERE s.name = ? AND o.name = ? AND o.type IN ('PK', 'UQ', 'C', 'F')",
      name, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  if (rows->row_count() == 0) [[unlikely]] return missing();
  const int64_t table = number(*rows, 0, 0);
  const StringView type = rows->text(0, 1);
  Text text(out);
  (text << "ALTER TABLE ").name(schema_.view(), rows->text(0, 2)) << " ADD ";
  UniquePointer<IResultSet> parts;
  status = type.equals("F") ? load_foreign_keys(table, &parts) : type.equals("C") ? load_checks(table, &parts) : load_indexes(table, &parts);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  for (uint64_t r = 0; r < parts->row_count();) {
    const uint64_t first = r, end = r = group_end(*parts, r);
    if (!same_name(parts->text(first, 0), name)) continue;
    if (type.equals("F")) foreign_key(text, *parts, first, end, true);
    else if (type.equals("C")) (text << "CONSTRAINT ").name(parts->text(first, 0)) << " CHECK " << parts->text(first, 1);
    else key_constraint(text, *parts, first, end, true);
    text << ";\n";
    return finish(text);
  }
  return missing();
}

// The indexes with this name: each table may have one.
DbStatus SqlServerConnection::Catalog::define_indexes(StringView name, String* out) {
  UniquePointer<IResultSet> tables;
  DbStatus status = ask_in_schema(
      "SELECT o.object_id, o.name FROM ~sys.indexes i JOIN ~sys.all_objects o ON o.object_id = i.object_id JOIN ~sys.schemas s ON s.schema_id = o.schema_id WHERE s.name = ? AND i.name = ? ORDER BY o.name", name,
      &tables);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  if (tables->row_count() == 0) [[unlikely]] return missing();
  Text text(out);
  for (uint64_t t = 0; t < tables->row_count(); ++t) {
    String table(a_);
    if (!Text(&table).name(schema_.view(), tables->text(t, 1)).ok()) [[unlikely]] return c_.no_memory();
    UniquePointer<IResultSet> rows;
    status = load_indexes(number(*tables, t, 0), &rows);
    if (status != DbStatus::Ok) [[unlikely]] return status;
    for (uint64_t r = 0; r < rows->row_count();) {
      const uint64_t first = r, end = r = group_end(*rows, r);
      if (!same_name(rows->text(first, kIndexName), name)) continue;
      if (flag(*rows, first, kIndexPrimary) || flag(*rows, first, kIndexConstraint)) {
        key_constraint(text << "ALTER TABLE " << table.view() << " ADD ", *rows, first, end, true);
        text << ";\n";
      } else {
        create_index(text, *rows, first, end, table.view());
      }
    }
  }
  return finish(text);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

DbCatalogShape SqlServerConnection::catalog_shape() const {
  DbCatalogShape shape;
  shape.databases = shape.schemas = true;
  shape.cross_database = !azure_ && edition_ != 6;   // (6: a pool of Azure Synapse, which is one database as well)
  shape.objects = ArrayView<const DbObjectKind>(kObjects);
  shape.table_parts = ArrayView<const DbObjectKind>(kTableParts);
  return shape;
}

DbStatus SqlServerConnection::current_scope(String* database, String* schema) {
  database->clear();
  schema->clear();
  UniquePointer<IResultSet> row;
  const DbStatus status = execute("SELECT DB_NAME(), SCHEMA_NAME()", &row);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  return row && database->assign(row->text(0, 0)) && schema->assign(row->text(0, 1)) ? DbStatus::Ok : no_memory();
}

DbStatus SqlServerConnection::use_database(StringView name) {
  if (!open_) [[unlikely]] return refuse(DbStatus::Closed, "the connection is closed");
  if (name.empty()) [[unlikely]] return refuse(DbStatus::InvalidArgument, "no database to use");
  if (!catalog_shape().cross_database) {
    if (same_name(name, session_.database.view())) {
      error_.clear();
      return DbStatus::Ok;
    }
    return refuse(DbStatus::NotSupported, "this server cannot change to another database: connect to that one");
  }
  String sql(allocator_);
  if (!sql.append("USE ") || !append_identifier(&sql, SqlDialect::SqlServer, name)) [[unlikely]] return no_memory();
  return execute(sql.view());
}

DbStatus SqlServerConnection::list_objects(DbObjectKind kind, const DbScope& scope, DbObjectList* out) {
  out->clear();
  Catalog catalog(*this);
  const bool global = kind == DbObjectKind::Database;
  DbStatus status = global ? DbStatus::Ok : catalog.enter(scope, kind != DbObjectKind::Schema);
  if (status == DbStatus::Ok) status = catalog.list(kind, scope.object, out);
  if (status != DbStatus::Ok) [[unlikely]] out->clear();
  return status;
}

DbStatus SqlServerConnection::object_definition(DbObjectKind kind, const DbScope& scope, String* out) {
  out->clear();
  Catalog catalog(*this);
  const bool database = kind == DbObjectKind::Database, schema = kind == DbObjectKind::Schema;
  DbStatus status = database ? DbStatus::Ok : catalog.enter(scope, !schema);
  const StringView object = !scope.object.empty() ? scope.object : database ? scope.database : schema ? scope.schema : StringView();
  if (status == DbStatus::Ok) status = catalog.define(kind, object, out);
  if (status != DbStatus::Ok) [[unlikely]] out->clear();
  return status;
}

bool SqlServerConnection::select_statement(DbObjectKind kind, const DbScope& scope, uint32_t limit, String* out) const {
  if (kind != DbObjectKind::Table && kind != DbObjectKind::View) return false;
  out->clear();
  Text text(out);
  text << "SELECT TOP (" << int64_t{limit} << ") * FROM ";
  if (!scope.database.empty()) text.name(scope.database) << (scope.schema.empty() ? ".." : ".");
  if (!scope.schema.empty()) text.name(scope.schema) << ".";
  text.name(scope.object);
  return text.ok();
}

}  // namespace database::sqlserver
