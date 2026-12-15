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
// What there is in an Oracle database, from the ALL_ views of its dictionary (which show what the user may see), and the statements that make its objects: from
// DBMS_METADATA, or put together from the same views.
#include "Database/Oracle/OracleConnection.hpp"

namespace database::oracle {

namespace {

constexpr DbObjectKind kObjects[] = {DbObjectKind::Table, DbObjectKind::View, DbObjectKind::MaterializedView, DbObjectKind::Sequence, DbObjectKind::Function, DbObjectKind::Procedure, DbObjectKind::Trigger, DbObjectKind::Type};
constexpr DbObjectKind kTableParts[] = {DbObjectKind::Column, DbObjectKind::Key, DbObjectKind::ForeignKey, DbObjectKind::Index, DbObjectKind::Trigger};

int64_t number(const IResultSet& rows, uint64_t row, uint32_t column) {
  int64_t v = 0;
  (void)rows.get_int(row, column, &v);   // (0 for NULL)
  return v;
}

// The row behind the ones that, like `row`, have its text in column 0: what belongs to one index or constraint, a row for each of its columns.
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
  Text& name(StringView text) {   // "NAME"
    ok_ = append_identifier(out_, SqlDialect::Oracle, text) && ok_;
    return *this;
  }
  Text& name(StringView schema, StringView text) { return name(schema) << ".", name(text); }
  Text& literal(StringView text) {
    ok_ = append_literal(out_, SqlDialect::Oracle, text) && ok_;
    return *this;
  }

 private:
  String* out_;
  bool ok_ = true;
};

// The columns of a columns query.
enum : uint32_t { kColumnName, kColumnType, kColumnTypeOwner, kColumnBytes, kColumnCharacters, kColumnUnit, kColumnPrecision, kColumnScale, kColumnNullable, kColumnVirtual, kColumnIdentity, kColumnDefault,
                  kColumnPrimary, kColumnComment, kColumnOnNull };
// Of a constraints query: one row for each of the columns in a constraint.
enum : uint32_t { kKeyName, kKeyType, kKeyColumn, kKeyStatus, kKeyGenerated, kKeyCondition };
// Of a foreign keys query.
enum : uint32_t { kForeignName, kForeignColumn, kForeignSchema, kForeignTable, kForeignReferenced, kForeignOnDelete, kForeignStatus, kForeignGenerated };
// Of an indexes query.
enum : uint32_t { kIndexName, kIndexOwner, kIndexType, kIndexUnique, kIndexStatus, kIndexColumn, kIndexDescending, kIndexExpression, kIndexTable };

// VARCHAR2(40 CHAR), NUMBER(10,2), "MDSYS"."SDO_GEOMETRY"
void column_type(Text& out, const IResultSet& rows, uint64_t r, bool quoted) {
  const StringView type = rows.text(r, kColumnType);
  const int64_t characters = number(rows, r, kColumnCharacters), precision = number(rows, r, kColumnPrecision), scale = number(rows, r, kColumnScale);
  if (type.equals("XMLTYPE")) {
    out << type;
  } else if (!rows.text(r, kColumnTypeOwner).empty()) {
    if (quoted) out.name(rows.text(r, kColumnTypeOwner), type);
    else out << rows.text(r, kColumnTypeOwner) << "." << type;
  } else if (type.equals("VARCHAR2") || type.equals("CHAR")) {
    out << type << "(" << characters << (rows.text(r, kColumnUnit).equals("C") ? " CHAR)" : " BYTE)");
  } else if (type.equals("NVARCHAR2") || type.equals("NCHAR")) {
    out << type << "(" << characters << ")";
  } else if (type.equals("RAW") || type.equals("UROWID")) {
    out << type << "(" << number(rows, r, kColumnBytes) << ")";
  } else if (type.equals("FLOAT")) {
    out << type << "(" << precision << ")";
  } else if (type.equals("NUMBER")) {
    out << type;
    if (!rows.is_null(r, kColumnPrecision)) {
      out << "(" << precision;
      if (scale) out << "," << scale;
      out << ")";
    } else if (!rows.is_null(r, kColumnScale)) {
      out << "(*," << scale << ")";
    }
  } else {
    out << type;   // (TIMESTAMP(6) WITH TIME ZONE and the like have their numbers in the name)
  }
}

// "(A, B)" of the rows [first, end).
void column_list(Text& out, const IResultSet& rows, uint64_t first, uint64_t end, uint32_t column, bool quoted) {
  for (uint64_t r = first; r < end; ++r) {
    out << (r == first ? "(" : ", ");
    if (quoted) out.name(rows.text(r, column));
    else out << rows.text(r, column);
  }
  out << ")";
}
void index_columns(Text& out, const IResultSet& rows, uint64_t first, uint64_t end, bool quoted) {
  for (uint64_t r = first; r < end; ++r) {
    out << (r == first ? "(" : ", ");
    // (a column that is sorted downwards is an expression as well, with its own name in it)
    if (!rows.text(r, kIndexExpression).empty()) out << rows.text(r, kIndexExpression);
    else if (quoted) out.name(rows.text(r, kIndexColumn));
    else out << rows.text(r, kIndexColumn);
    if (rows.text(r, kIndexDescending).equals("DESC")) out << " DESC";
  }
  out << ")";
}

// A check that only says NOT NULL, which belongs to the column.
bool is_not_null(const IResultSet& rows, uint64_t r) {
  return rows.text(r, kKeyType).equals("C") && rows.text(r, kKeyGenerated).equals("GENERATED NAME") && rows.text(r, kKeyCondition).starts_with('"') && rows.text(r, kKeyCondition).ends_with("\" IS NOT NULL");
}

void constraint_name(Text& out, StringView name, StringView generated) {
  if (generated.equals("USER NAME")) (out << "CONSTRAINT ").name(name) << " ";
}
// CONSTRAINT "PK_T" PRIMARY KEY ("ID")
void key_constraint(Text& out, const IResultSet& rows, uint64_t first, uint64_t end) {
  constraint_name(out, rows.text(first, kKeyName), rows.text(first, kKeyGenerated));
  const StringView type = rows.text(first, kKeyType);
  if (type.equals("C")) {
    out << "CHECK (" << rows.text(first, kKeyCondition) << ")";
  } else {
    out << (type.equals("P") ? "PRIMARY KEY " : "UNIQUE ");
    column_list(out, rows, first, end, kKeyColumn, true);
  }
  if (rows.text(first, kKeyStatus).equals("DISABLED")) out << " DISABLE";
}
void foreign_key(Text& out, const IResultSet& rows, uint64_t first, uint64_t end) {
  constraint_name(out, rows.text(first, kForeignName), rows.text(first, kForeignGenerated));
  out << "FOREIGN KEY ";
  column_list(out, rows, first, end, kForeignColumn, true);
  (out << " REFERENCES ").name(rows.text(first, kForeignSchema), rows.text(first, kForeignTable)) << " ";
  column_list(out, rows, first, end, kForeignReferenced, true);
  if (const StringView rule = rows.text(first, kForeignOnDelete); !rule.empty() && !rule.equals("NO ACTION")) out << " ON DELETE " << rule;
  if (rows.text(first, kForeignStatus).equals("DISABLED")) out << " DISABLE";
}
void create_index(Text& out, const IResultSet& rows, uint64_t first, uint64_t end, StringView table_schema) {
  const StringView type = rows.text(first, kIndexType);
  out << "CREATE " << (rows.text(first, kIndexUnique).equals("UNIQUE") ? "UNIQUE " : "") << (type.find("BITMAP") != StringView::npos ? "BITMAP " : "") << "INDEX ";
  (out.name(rows.text(first, kIndexOwner), rows.text(first, kIndexName)) << " ON ").name(table_schema, rows.text(first, kIndexTable)) << " ";
  index_columns(out, rows, first, end, true);
  if (type.ends_with("/REV")) out << " REVERSE";
  out << ";\n";
}

}  // namespace

class OracleConnection::Catalog {
 public:
  explicit Catalog(OracleConnection& connection) : c_(connection), a_(connection.allocator_), schema_(a_) {}

  // (There is one database, so whatever scope.database says, it is that one.)
  DbStatus enter(const DbScope& scope) {
    if (!scope.schema.empty()) return schema_.assign(scope.schema) ? DbStatus::Ok : c_.no_memory();
    String database(a_);
    return c_.current_scope(&database, &schema_);
  }

  DbStatus list(DbObjectKind kind, StringView object, DbObjectList* out);
  DbStatus define(DbObjectKind kind, StringView object, String* out);

 private:
  DbStatus ask(StringView sql, ArrayView<const DbParam> params, UniquePointer<IResultSet>* rows) {
    const DbStatus status = c_.execute(sql, params, rows);
    return status == DbStatus::Ok && !*rows ? c_.no_memory() : status;
  }
  // With the schema as the first parameter, and `name` (if it is not empty) as the second.
  DbStatus ask_in_schema(StringView sql, StringView name, UniquePointer<IResultSet>* rows) {
    const DbParam params[] = {DbParam::from_text(schema_.view()), DbParam::from_text(name)};
    return ask(sql, ArrayView<const DbParam>(params).first(name.empty() ? 1 : 2), rows);
  }
  DbStatus load_columns(StringView table, UniquePointer<IResultSet>* rows);
  DbStatus load_keys(StringView table, UniquePointer<IResultSet>* rows);
  DbStatus load_foreign_keys(StringView table, UniquePointer<IResultSet>* rows);
  DbStatus load_indexes(StringView name, bool of_table, UniquePointer<IResultSet>* rows);

  DbObject* add(DbObjectList* out, DbObjectKind kind, StringView name);
  DbStatus list_parts(DbObjectKind kind, StringView table, DbObjectList* out);
  DbStatus list_triggers(StringView table, DbObjectList* out);

  DbStatus missing() { return c_.refuse(DbStatus::InvalidArgument, "there is no such object, or you may not see it"); }
  // (The text of another user's view is empty without the right to see it.)
  DbStatus hidden() { return c_.refuse(DbStatus::NotSupported, "the server does not show the text of this object: you have no right to see it"); }
  DbStatus finish(const Text& text) { return text.ok() ? DbStatus::Ok : c_.no_memory(); }
  DbStatus ask_metadata(StringView type, StringView name, String* out);
  DbStatus define_source(StringView name, StringView type, StringView body, String* out);
  DbStatus define_table(StringView name, String* out);
  DbStatus define_view(StringView name, String* out);
  DbStatus define_materialized_view(StringView name, String* out);
  DbStatus define_sequence(StringView name, String* out);
  DbStatus define_constraint(StringView name, StringView table, bool foreign, String* out);
  DbStatus define_index(StringView name, String* out);
  DbStatus add_table_extras(StringView name, String* out);

  OracleConnection& c_;
  allocators::IAllocator& a_;
  String schema_;
};

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Questions

DbStatus OracleConnection::Catalog::load_columns(StringView table, UniquePointer<IResultSet>* rows) {
  return ask_in_schema(
      "SELECT c.COLUMN_NAME, c.DATA_TYPE, c.DATA_TYPE_OWNER, c.DATA_LENGTH, c.CHAR_LENGTH, c.CHAR_USED, c.DATA_PRECISION, c.DATA_SCALE, c.NULLABLE, c.VIRTUAL_COLUMN, "
      "(SELECT i.GENERATION_TYPE FROM ALL_TAB_IDENTITY_COLS i WHERE i.OWNER = c.OWNER AND i.TABLE_NAME = c.TABLE_NAME AND i.COLUMN_NAME = c.COLUMN_NAME), c.DATA_DEFAULT, "
      "CASE WHEN EXISTS (SELECT 1 FROM ALL_CONSTRAINTS k JOIN ALL_CONS_COLUMNS kc ON kc.OWNER = k.OWNER AND kc.CONSTRAINT_NAME = k.CONSTRAINT_NAME WHERE k.CONSTRAINT_TYPE = 'P' AND k.OWNER = c.OWNER "
      "AND k.TABLE_NAME = c.TABLE_NAME AND kc.COLUMN_NAME = c.COLUMN_NAME) THEN 1 ELSE 0 END, m.COMMENTS, c.DEFAULT_ON_NULL FROM ALL_TAB_COLS c "
      "LEFT JOIN ALL_COL_COMMENTS m ON m.OWNER = c.OWNER AND m.TABLE_NAME = c.TABLE_NAME AND m.COLUMN_NAME = c.COLUMN_NAME "
      "WHERE c.OWNER = ? AND c.TABLE_NAME = ? AND c.HIDDEN_COLUMN = 'NO' ORDER BY c.COLUMN_ID",
      table, rows);
}

DbStatus OracleConnection::Catalog::load_keys(StringView table, UniquePointer<IResultSet>* rows) {
  return ask_in_schema(
      "SELECT k.CONSTRAINT_NAME, k.CONSTRAINT_TYPE, c.COLUMN_NAME, k.STATUS, k.GENERATED, k.SEARCH_CONDITION FROM ALL_CONSTRAINTS k "
      "LEFT JOIN ALL_CONS_COLUMNS c ON c.OWNER = k.OWNER AND c.CONSTRAINT_NAME = k.CONSTRAINT_NAME AND c.TABLE_NAME = k.TABLE_NAME "
      "WHERE k.OWNER = ? AND k.TABLE_NAME = ? AND k.CONSTRAINT_TYPE IN ('P', 'U', 'C') ORDER BY DECODE(k.CONSTRAINT_TYPE, 'P', 1, 'U', 2, 3), k.CONSTRAINT_NAME, c.POSITION",
      table, rows);
}

DbStatus OracleConnection::Catalog::load_foreign_keys(StringView table, UniquePointer<IResultSet>* rows) {
  return ask_in_schema(
      "SELECT k.CONSTRAINT_NAME, c.COLUMN_NAME, k.R_OWNER, rc.TABLE_NAME, rc.COLUMN_NAME, k.DELETE_RULE, k.STATUS, k.GENERATED FROM ALL_CONSTRAINTS k "
      "JOIN ALL_CONS_COLUMNS c ON c.OWNER = k.OWNER AND c.CONSTRAINT_NAME = k.CONSTRAINT_NAME AND c.TABLE_NAME = k.TABLE_NAME "
      "LEFT JOIN ALL_CONS_COLUMNS rc ON rc.OWNER = k.R_OWNER AND rc.CONSTRAINT_NAME = k.R_CONSTRAINT_NAME AND rc.POSITION = c.POSITION "
      "WHERE k.OWNER = ? AND k.TABLE_NAME = ? AND k.CONSTRAINT_TYPE = 'R' ORDER BY k.CONSTRAINT_NAME, c.POSITION",
      table, rows);
}

// The indexes of a table without the ones that are there for a key; or the one index with this name.
DbStatus OracleConnection::Catalog::load_indexes(StringView name, bool of_table, UniquePointer<IResultSet>* rows) {
  String sql(a_);
  if (!sql.append("SELECT i.INDEX_NAME, i.OWNER, i.INDEX_TYPE, i.UNIQUENESS, i.STATUS, c.COLUMN_NAME, c.DESCEND, e.COLUMN_EXPRESSION, i.TABLE_NAME, i.TABLE_OWNER FROM ALL_INDEXES i "
                  "JOIN ALL_IND_COLUMNS c ON c.INDEX_OWNER = i.OWNER AND c.INDEX_NAME = i.INDEX_NAME "
                  "LEFT JOIN ALL_IND_EXPRESSIONS e ON e.INDEX_OWNER = c.INDEX_OWNER AND e.INDEX_NAME = c.INDEX_NAME AND e.COLUMN_POSITION = c.COLUMN_POSITION ") ||
      !sql.append(of_table ? "WHERE i.TABLE_OWNER = ? AND i.TABLE_NAME = ? AND i.INDEX_TYPE <> 'LOB' AND NOT EXISTS (SELECT 1 FROM ALL_CONSTRAINTS k WHERE k.OWNER = i.TABLE_OWNER "
                             "AND k.TABLE_NAME = i.TABLE_NAME AND k.CONSTRAINT_TYPE IN ('P', 'U') AND k.INDEX_NAME = i.INDEX_NAME) "
                           : "WHERE i.OWNER = ? AND i.INDEX_NAME = ? ") ||
      !sql.append("ORDER BY i.INDEX_NAME, i.OWNER, c.COLUMN_POSITION")) [[unlikely]]
    return c_.no_memory();
  return ask_in_schema(sql.view(), name, rows);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Lists

DbObject* OracleConnection::Catalog::add(DbObjectList* out, DbObjectKind kind, StringView name) {
  DbObject object(a_);
  object.kind = kind;
  if (!object.name.assign(name) || !out->push_back(util::move(object))) [[unlikely]] return nullptr;
  return &(*out)[out->count() - 1];
}

DbStatus OracleConnection::Catalog::list(DbObjectKind kind, StringView object, DbObjectList* out) {
  // Each of these gives: name, detail, comment, whether it is the server's own.
  StringView sql;
  switch (kind) {
    case DbObjectKind::Schema: sql = "SELECT u.USERNAME, NULL, NULL, CASE u.ORACLE_MAINTAINED WHEN 'Y' THEN 1 ELSE 0 END FROM ALL_USERS u ORDER BY u.USERNAME"; break;
#define TCOS_OBJECTS_OF(detail, comment, more, where)                                                                                                                       \
  "SELECT o.OBJECT_NAME, " detail " || CASE o.STATUS WHEN 'INVALID' THEN ' (invalid)' END, " comment ", CASE o.ORACLE_MAINTAINED WHEN 'Y' THEN 1 ELSE 0 END FROM ALL_OBJECTS o " more \
  "WHERE o.OWNER = ? AND o.SUBOBJECT_NAME IS NULL AND " where " ORDER BY o.OBJECT_NAME"
#define TCOS_TABLE_COMMENTS "LEFT JOIN ALL_TAB_COMMENTS m ON m.OWNER = o.OWNER AND m.TABLE_NAME = o.OBJECT_NAME "
    case DbObjectKind::Table:   // (without what only stores a part of something else, and what is in the recycle bin)
      sql = TCOS_OBJECTS_OF("CASE WHEN t.TEMPORARY = 'Y' THEN 'temporary' WHEN t.IOT_TYPE = 'IOT' THEN 'index-organized' END", "m.COMMENTS",
                            "JOIN ALL_ALL_TABLES t ON t.OWNER = o.OWNER AND t.TABLE_NAME = o.OBJECT_NAME " TCOS_TABLE_COMMENTS,
                            "o.OBJECT_TYPE = 'TABLE' AND t.NESTED = 'NO' AND t.SECONDARY = 'N' AND t.DROPPED = 'NO' AND (t.IOT_TYPE IS NULL OR t.IOT_TYPE = 'IOT') "
                            "AND NOT EXISTS (SELECT 1 FROM ALL_MVIEWS v WHERE v.OWNER = o.OWNER AND v.MVIEW_NAME = o.OBJECT_NAME)");
      break;
    case DbObjectKind::View: sql = TCOS_OBJECTS_OF("NULL", "m.COMMENTS", TCOS_TABLE_COMMENTS, "o.OBJECT_TYPE = 'VIEW'"); break;
    case DbObjectKind::MaterializedView:
      sql = TCOS_OBJECTS_OF("'refresh ' || LOWER(v.REFRESH_METHOD) || ' on ' || LOWER(v.REFRESH_MODE)", "m.COMMENTS",
                            "JOIN ALL_MVIEWS v ON v.OWNER = o.OWNER AND v.MVIEW_NAME = o.OBJECT_NAME LEFT JOIN ALL_MVIEW_COMMENTS m ON m.OWNER = o.OWNER AND m.MVIEW_NAME = o.OBJECT_NAME ",
                            "o.OBJECT_TYPE = 'MATERIALIZED VIEW'");
      break;
    case DbObjectKind::Sequence: sql = TCOS_OBJECTS_OF("NULL", "NULL", "", "o.OBJECT_TYPE = 'SEQUENCE' AND o.GENERATED = 'N'"); break;   // (not those of identity columns)
    case DbObjectKind::Function: sql = TCOS_OBJECTS_OF("NULL", "NULL", "", "o.OBJECT_TYPE = 'FUNCTION'"); break;
    case DbObjectKind::Procedure: sql = TCOS_OBJECTS_OF("CASE o.OBJECT_TYPE WHEN 'PACKAGE' THEN 'package' END", "NULL", "", "o.OBJECT_TYPE IN ('PROCEDURE', 'PACKAGE')"); break;
    case DbObjectKind::Type:
      sql = TCOS_OBJECTS_OF("LOWER(t.TYPECODE)", "NULL", "LEFT JOIN ALL_TYPES t ON t.OWNER = o.OWNER AND t.TYPE_NAME = o.OBJECT_NAME ", "o.OBJECT_TYPE = 'TYPE' AND o.GENERATED = 'N'");
      break;
#undef TCOS_TABLE_COMMENTS
#undef TCOS_OBJECTS_OF
    case DbObjectKind::Column: case DbObjectKind::Key: case DbObjectKind::ForeignKey: case DbObjectKind::Index: return list_parts(kind, object, out);
    case DbObjectKind::Trigger: return list_triggers(object, out);
    default: return c_.refuse(DbStatus::NotSupported, "Oracle has no such objects");
  }
  UniquePointer<IResultSet> rows;
  const DbStatus status = kind == DbObjectKind::Schema ? ask(sql, ArrayView<const DbParam>(), &rows) : ask_in_schema(sql, StringView(), &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  for (uint64_t r = 0; r < rows->row_count(); ++r) {
    DbObject* o = add(out, kind, rows->text(r, 0));
    if (!o || !o->detail.assign(rows->text(r, 1).trimmed()) || !o->comment.assign(rows->text(r, 2))) [[unlikely]] return c_.no_memory();
    o->system = number(*rows, r, 3) != 0;
  }
  return DbStatus::Ok;
}

DbStatus OracleConnection::Catalog::list_parts(DbObjectKind kind, StringView table, DbObjectList* out) {
  if (table.empty()) [[unlikely]] return c_.refuse(DbStatus::InvalidArgument, "of which table?");
  UniquePointer<IResultSet> rows;
  const DbStatus status = kind == DbObjectKind::Column ? load_columns(table, &rows) : kind == DbObjectKind::Key ? load_keys(table, &rows) : kind == DbObjectKind::ForeignKey ? load_foreign_keys(table, &rows) : load_indexes(table, true, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  for (uint64_t r = 0; r < rows->row_count();) {
    const uint64_t first = r, end = r = kind == DbObjectKind::Column ? r + 1 : group_end(*rows, r);
    if (kind == DbObjectKind::Key && is_not_null(*rows, first)) continue;
    DbObject* o = add(out, kind, rows->text(first, 0));
    if (!o) [[unlikely]] return c_.no_memory();
    Text detail(&o->detail);
    if (kind == DbObjectKind::Column) {
      column_type(detail, *rows, first, false);
      o->nullable = !rows->text(first, kColumnNullable).equals("N");
      o->primary_key = number(*rows, first, kColumnPrimary) != 0;
      if (!o->comment.assign(rows->text(first, kColumnComment))) [[unlikely]] return c_.no_memory();
    } else if (kind == DbObjectKind::Key) {
      const StringView type = rows->text(first, kKeyType);
      if (type.equals("C")) {
        detail << "CHECK (" << rows->text(first, kKeyCondition) << ")";
      } else {
        detail << (type.equals("P") ? "PRIMARY KEY " : "UNIQUE ");
        column_list(detail, *rows, first, end, kKeyColumn, false);
      }
      if (rows->text(first, kKeyStatus).equals("DISABLED")) detail << " (disabled)";
    } else if (kind == DbObjectKind::ForeignKey) {
      column_list(detail, *rows, first, end, kForeignColumn, false);
      detail << " -> " << rows->text(first, kForeignSchema) << "." << rows->text(first, kForeignTable) << " ";
      column_list(detail, *rows, first, end, kForeignReferenced, false);
      if (rows->text(first, kForeignStatus).equals("DISABLED")) detail << " (disabled)";
    } else {
      const StringView type = rows->text(first, kIndexType);
      if (rows->text(first, kIndexUnique).equals("UNIQUE")) detail << "unique ";
      if (type.find("BITMAP") != StringView::npos) detail << "bitmap ";
      if (type.equals("DOMAIN")) detail << "domain ";
      index_columns(detail, *rows, first, end, false);
      if (rows->text(first, kIndexStatus).equals("UNUSABLE")) detail << " (unusable)";
    }
    if (!detail.ok()) [[unlikely]] return c_.no_memory();
  }
  return DbStatus::Ok;
}

// The triggers of one table, or all that belong to the schema.
DbStatus OracleConnection::Catalog::list_triggers(StringView table, DbObjectList* out) {
  String sql(a_);
  if (!sql.append("SELECT t.TRIGGER_NAME, t.TRIGGER_TYPE, t.TRIGGERING_EVENT, t.TABLE_NAME, t.STATUS, CASE o.ORACLE_MAINTAINED WHEN 'Y' THEN 1 ELSE 0 END FROM ALL_TRIGGERS t "
                  "LEFT JOIN ALL_OBJECTS o ON o.OWNER = t.OWNER AND o.OBJECT_NAME = t.TRIGGER_NAME AND o.OBJECT_TYPE = 'TRIGGER' ") ||
      !sql.append(table.empty() ? "WHERE t.OWNER = ?" : "WHERE t.TABLE_OWNER = ? AND t.TABLE_NAME = ?") || !sql.append(" ORDER BY t.TRIGGER_NAME")) [[unlikely]]
    return c_.no_memory();
  UniquePointer<IResultSet> rows;
  const DbStatus status = ask_in_schema(sql.view(), table, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  for (uint64_t r = 0; r < rows->row_count(); ++r) {
    DbObject* o = add(out, DbObjectKind::Trigger, rows->text(r, 0));
    if (!o) [[unlikely]] return c_.no_memory();
    o->system = number(*rows, r, 5) != 0;
    Text detail(&o->detail);
    detail << rows->text(r, 1) << " " << rows->text(r, 2).trimmed();
    if (table.empty() && !rows->is_null(r, 3)) detail << " ON " << rows->text(r, 3);
    if (rows->text(r, 4).equals("DISABLED")) detail << " (disabled)";
    if (!detail.ok()) [[unlikely]] return c_.no_memory();
  }
  return DbStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Definitions

// What DBMS_METADATA has. Leaves `out` empty (and gives Ok) when the server has an error instead: the caller then goes without it.
DbStatus OracleConnection::Catalog::ask_metadata(StringView type, StringView name, String* out) {
  DbStatus status = c_.execute("BEGIN DBMS_METADATA.SET_TRANSFORM_PARAM(DBMS_METADATA.SESSION_TRANSFORM, 'SQLTERMINATOR', TRUE); END;");
  if (status == DbStatus::Server) return DbStatus::Ok;
  if (status != DbStatus::Ok) [[unlikely]] return status;
  const bool user = type.equals("USER");
  const DbParam params[] = {DbParam::from_text(type), DbParam::from_text(name), DbParam::from_text(schema_.view())};
  UniquePointer<IResultSet> rows;
  status = ask(user ? "SELECT DBMS_METADATA.GET_DDL(?, ?) FROM DUAL" : "SELECT DBMS_METADATA.GET_DDL(?, ?, ?) FROM DUAL", ArrayView<const DbParam>(params).first(user ? 2 : 3), &rows);
  if (status == DbStatus::Server) return DbStatus::Ok;
  if (status != DbStatus::Ok) [[unlikely]] return status;
  const StringView text = rows->text(0, 0).trimmed();
  return text.empty() || (out->append(text) && out->push_back('\n')) ? DbStatus::Ok : c_.no_memory();
}

DbStatus OracleConnection::Catalog::define(DbObjectKind kind, StringView object, String* out) {
  if (object.empty()) [[unlikely]] return c_.refuse(DbStatus::InvalidArgument, "which object?");
  StringView type, body;
  String table(a_);
  UniquePointer<IResultSet> rows;
  DbStatus status = DbStatus::Ok;
  switch (kind) {
    case DbObjectKind::Table: type = "TABLE"; break;
    case DbObjectKind::View: type = "VIEW"; break;
    case DbObjectKind::MaterializedView: type = "MATERIALIZED_VIEW"; break;
    case DbObjectKind::Sequence: type = "SEQUENCE"; break;
    case DbObjectKind::Function: type = "FUNCTION"; break;
    case DbObjectKind::Trigger: type = "TRIGGER"; break;
    case DbObjectKind::Type: type = "TYPE", body = "TYPE BODY"; break;
    case DbObjectKind::Index: type = "INDEX"; break;
    case DbObjectKind::Schema: type = "USER"; break;
    case DbObjectKind::Procedure:
      status = ask_in_schema("SELECT o.OBJECT_TYPE FROM ALL_OBJECTS o WHERE o.OWNER = ? AND o.OBJECT_NAME = ? AND o.OBJECT_TYPE IN ('PROCEDURE', 'PACKAGE')", object, &rows);
      if (status != DbStatus::Ok) [[unlikely]] return status;
      if (rows->row_count() == 0) [[unlikely]] return missing();
      type = "PROCEDURE";
      if (rows->text(0, 0).equals("PACKAGE")) type = "PACKAGE", body = "PACKAGE BODY";
      break;
    case DbObjectKind::Key: case DbObjectKind::ForeignKey:
      status = ask_in_schema("SELECT k.CONSTRAINT_TYPE, k.TABLE_NAME FROM ALL_CONSTRAINTS k WHERE k.OWNER = ? AND k.CONSTRAINT_NAME = ?", object, &rows);
      if (status != DbStatus::Ok) [[unlikely]] return status;
      if (rows->row_count() == 0) [[unlikely]] return missing();
      type = rows->text(0, 0).equals("R") ? "REF_CONSTRAINT" : "CONSTRAINT";
      if (!table.assign(rows->text(0, 1))) [[unlikely]] return c_.no_memory();
      break;
    default: return c_.refuse(DbStatus::NotSupported, "there is no statement that makes only this");
  }
  status = ask_metadata(type, object, out);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  if (!out->empty()) return kind == DbObjectKind::Table ? add_table_extras(object, out) : DbStatus::Ok;
  switch (kind) {
    case DbObjectKind::Table: return define_table(object, out);
    case DbObjectKind::View: return define_view(object, out);
    case DbObjectKind::MaterializedView: return define_materialized_view(object, out);
    case DbObjectKind::Sequence: return define_sequence(object, out);
    case DbObjectKind::Index: return define_index(object, out);
    case DbObjectKind::Key: case DbObjectKind::ForeignKey: return define_constraint(object, table.view(), type.equals("REF_CONSTRAINT"), out);
    case DbObjectKind::Schema: return c_.refuse(DbStatus::NotSupported, "the server shows how a user was made only to administrators");
    default: return define_source(object, type, body, out);
  }
}

// The text of something written in PL/SQL, as it was given to the server but for its first words.
DbStatus OracleConnection::Catalog::define_source(StringView name, StringView type, StringView body, String* out) {
  const DbParam params[] = {DbParam::from_text(schema_.view()), DbParam::from_text(name), DbParam::from_text(type), DbParam::from_text(body)};
  UniquePointer<IResultSet> rows;
  const DbStatus status = ask("SELECT s.TYPE, s.TEXT FROM ALL_SOURCE s WHERE s.OWNER = ? AND s.NAME = ? AND s.TYPE IN (?, ?) ORDER BY s.TYPE, s.LINE", ArrayView<const DbParam>(params), &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  if (rows->row_count() == 0) [[unlikely]] return missing();
  Text text(out);
  for (uint64_t r = 0; r < rows->row_count();) {
    const uint64_t end = group_end(*rows, r);
    text << "CREATE OR REPLACE ";
    for (; r < end; ++r) text << rows->text(r, 1);
    text << (out->view().ends_with('\n') ? "/\n" : "\n/\n");
  }
  return finish(text);
}

// The indexes and comments of a table, as statements behind the one that makes it.
DbStatus OracleConnection::Catalog::add_table_extras(StringView name, String* out) {
  UniquePointer<IResultSet> rows;
  DbStatus status = load_indexes(name, true, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  Text text(out);
  for (uint64_t r = 0; r < rows->row_count();) {
    const uint64_t first = r, end = r = group_end(*rows, r);
    if (rows->text(first, kIndexType).equals("DOMAIN")) {   // (made by a program of its own, with options that are not in these views)
      status = ask_metadata("INDEX", rows->text(first, kIndexName), out);
      if (status != DbStatus::Ok) [[unlikely]] return status;
    } else {
      create_index(text, *rows, first, end, schema_.view());
    }
  }
  status = ask_in_schema("SELECT m.COMMENTS FROM ALL_TAB_COMMENTS m WHERE m.OWNER = ? AND m.TABLE_NAME = ? AND m.COMMENTS IS NOT NULL", name, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  if (rows->row_count()) ((text << "COMMENT ON TABLE ").name(schema_.view(), name) << " IS ").literal(rows->text(0, 0)) << ";\n";
  status = ask_in_schema("SELECT m.COLUMN_NAME, m.COMMENTS FROM ALL_COL_COMMENTS m WHERE m.OWNER = ? AND m.TABLE_NAME = ? AND m.COMMENTS IS NOT NULL", name, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  for (uint64_t r = 0; r < rows->row_count(); ++r)
    (((text << "COMMENT ON COLUMN ").name(schema_.view(), name) << ".").name(rows->text(r, 0)) << " IS ").literal(rows->text(r, 1)) << ";\n";
  return finish(text);
}

DbStatus OracleConnection::Catalog::define_table(StringView name, String* out) {
  UniquePointer<IResultSet> table, columns, keys, foreign;
  DbStatus status = ask_in_schema("SELECT t.TEMPORARY, t.DURATION, t.IOT_TYPE FROM ALL_ALL_TABLES t WHERE t.OWNER = ? AND t.TABLE_NAME = ?", name, &table);
  if (status == DbStatus::Ok && table->row_count() == 0) [[unlikely]] return missing();
  if (status == DbStatus::Ok) status = load_columns(name, &columns);
  if (status == DbStatus::Ok) status = load_keys(name, &keys);
  if (status == DbStatus::Ok) status = load_foreign_keys(name, &foreign);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  const bool temporary = table->text(0, 0).equals("Y");
  Text text(out);
  (text << (temporary ? "CREATE GLOBAL TEMPORARY TABLE " : "CREATE TABLE ")).name(schema_.view(), name) << " (";
  for (uint64_t r = 0; r < columns->row_count(); ++r) {
    (text << (r ? ",\n    " : "\n    ")).name(columns->text(r, kColumnName)) << " ";
    column_type(text, *columns, r, true);
    const StringView value = columns->text(r, kColumnDefault).trimmed();
    const bool on_null = columns->text(r, kColumnOnNull).equals("YES");
    if (columns->text(r, kColumnVirtual).equals("YES")) text << " GENERATED ALWAYS AS (" << value << ") VIRTUAL";
    else if (!columns->is_null(r, kColumnIdentity)) text << " GENERATED " << columns->text(r, kColumnIdentity) << (on_null ? " ON NULL" : "") << " AS IDENTITY";   // (ALWAYS or BY DEFAULT)
    else if (!value.empty()) text << " DEFAULT " << (on_null ? "ON NULL " : "") << value;
    if (columns->text(r, kColumnNullable).equals("N") && number(*columns, r, kColumnPrimary) == 0) text << " NOT NULL";
  }
  for (uint64_t r = 0; r < keys->row_count();) {
    const uint64_t first = r, end = r = group_end(*keys, r);
    if (!is_not_null(*keys, first)) key_constraint(text << ",\n    ", *keys, first, end);
  }
  for (uint64_t r = 0; r < foreign->row_count();) {
    const uint64_t first = r, end = r = group_end(*foreign, r);
    if (!foreign->is_null(first, kForeignTable)) foreign_key(text << ",\n    ", *foreign, first, end);
  }
  text << "\n)";
  if (temporary) text << (table->text(0, 1).equals("SYS$SESSION") ? " ON COMMIT PRESERVE ROWS" : " ON COMMIT DELETE ROWS");
  if (table->text(0, 2).equals("IOT")) text << " ORGANIZATION INDEX";
  text << ";\n";
  return text.ok() ? add_table_extras(name, out) : c_.no_memory();
}

DbStatus OracleConnection::Catalog::define_view(StringView name, String* out) {
  UniquePointer<IResultSet> view, columns;
  DbStatus status = ask_in_schema("SELECT v.READ_ONLY, v.TEXT FROM ALL_VIEWS v WHERE v.OWNER = ? AND v.VIEW_NAME = ?", name, &view);
  if (status == DbStatus::Ok && view->row_count() == 0) [[unlikely]] return missing();
  if (status == DbStatus::Ok && view->text(0, 1).trimmed().empty()) [[unlikely]] return hidden();
  if (status == DbStatus::Ok) status = load_columns(name, &columns);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  Text text(out);
  (text << "CREATE OR REPLACE VIEW ").name(schema_.view(), name);
  if (columns->row_count()) column_list(text << " ", *columns, 0, columns->row_count(), kColumnName, true);
  text << " AS\n" << view->text(0, 1).trimmed() << ";\n";   // (WITH READ ONLY and WITH CHECK OPTION are in the text)
  return finish(text);
}

DbStatus OracleConnection::Catalog::define_materialized_view(StringView name, String* out) {
  UniquePointer<IResultSet> rows;
  const DbStatus status = ask_in_schema("SELECT v.REFRESH_METHOD, v.REFRESH_MODE, v.QUERY FROM ALL_MVIEWS v WHERE v.OWNER = ? AND v.MVIEW_NAME = ?", name, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  if (rows->row_count() == 0) [[unlikely]] return missing();
  if (rows->text(0, 2).trimmed().empty()) [[unlikely]] return hidden();
  const StringView method = rows->text(0, 0), mode = rows->text(0, 1);
  Text text(out);
  (text << "CREATE MATERIALIZED VIEW ").name(schema_.view(), name);
  if (method.equals("NEVER") || mode.equals("NEVER")) text << " NEVER REFRESH";
  else text << " REFRESH " << method << " ON " << mode;
  text << " AS\n" << rows->text(0, 2).trimmed() << ";\n";
  return finish(text);
}

DbStatus OracleConnection::Catalog::define_sequence(StringView name, String* out) {
  UniquePointer<IResultSet> rows;
  const DbStatus status = ask_in_schema(
      "SELECT s.LAST_NUMBER, s.INCREMENT_BY, s.MIN_VALUE, s.MAX_VALUE, s.CYCLE_FLAG, s.CACHE_SIZE, s.ORDER_FLAG FROM ALL_SEQUENCES s WHERE s.SEQUENCE_OWNER = ? AND s.SEQUENCE_NAME = ?", name, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  if (rows->row_count() == 0) [[unlikely]] return missing();
  Text text(out);
  (text << "CREATE SEQUENCE ").name(schema_.view(), name) << " START WITH " << rows->text(0, 0) << " INCREMENT BY " << rows->text(0, 1) << " MINVALUE " << rows->text(0, 2) << " MAXVALUE " << rows->text(0, 3)
                                                          << (rows->text(0, 4).equals("Y") ? " CYCLE" : " NOCYCLE");
  if (number(*rows, 0, 5) == 0) text << " NOCACHE";
  else text << " CACHE " << rows->text(0, 5);
  text << (rows->text(0, 6).equals("Y") ? " ORDER;\n" : " NOORDER;\n");
  return finish(text);
}

DbStatus OracleConnection::Catalog::define_constraint(StringView name, StringView table, bool foreign, String* out) {
  UniquePointer<IResultSet> rows;
  const DbStatus status = foreign ? load_foreign_keys(table, &rows) : load_keys(table, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  for (uint64_t r = 0; r < rows->row_count();) {
    const uint64_t first = r, end = r = group_end(*rows, r);
    if (!rows->text(first, 0).equals(name) || (foreign && rows->is_null(first, kForeignTable))) continue;
    Text text(out);
    (text << "ALTER TABLE ").name(schema_.view(), table) << " ADD ";
    if (foreign) foreign_key(text, *rows, first, end);
    else key_constraint(text, *rows, first, end);
    text << ";\n";
    return finish(text);
  }
  return missing();
}

DbStatus OracleConnection::Catalog::define_index(StringView name, String* out) {
  UniquePointer<IResultSet> rows;
  const DbStatus status = load_indexes(name, false, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  if (rows->row_count() == 0) [[unlikely]] return missing();
  if (rows->text(0, kIndexType).equals("DOMAIN")) [[unlikely]] return c_.refuse(DbStatus::NotSupported, "only DBMS_METADATA, which may not be used here, knows how this kind of index is made");
  Text text(out);
  create_index(text, *rows, 0, rows->row_count(), rows->text(0, 9));
  return finish(text);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

DbCatalogShape OracleConnection::catalog_shape() const {
  DbCatalogShape shape;
  shape.schemas = true;
  shape.objects = ArrayView<const DbObjectKind>(kObjects);
  shape.table_parts = ArrayView<const DbObjectKind>(kTableParts);
  return shape;
}

DbStatus OracleConnection::current_scope(String* database, String* schema) {
  database->clear();
  schema->clear();
  UniquePointer<IResultSet> row;
  const DbStatus status = execute("SELECT SYS_CONTEXT('USERENV', 'SERVICE_NAME'), SYS_CONTEXT('USERENV', 'CURRENT_SCHEMA') FROM DUAL", &row);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  return row && database->assign(row->text(0, 0)) && schema->assign(row->text(0, 1)) ? DbStatus::Ok : no_memory();
}

DbStatus OracleConnection::list_objects(DbObjectKind kind, const DbScope& scope, DbObjectList* out) {
  out->clear();
  Catalog catalog(*this);
  DbStatus status = kind == DbObjectKind::Schema ? DbStatus::Ok : catalog.enter(scope);
  if (status == DbStatus::Ok) status = catalog.list(kind, scope.object, out);
  if (status != DbStatus::Ok) [[unlikely]] out->clear();
  return status;
}

DbStatus OracleConnection::object_definition(DbObjectKind kind, const DbScope& scope, String* out) {
  out->clear();
  Catalog catalog(*this);
  const bool schema = kind == DbObjectKind::Schema;
  DbStatus status = schema ? DbStatus::Ok : catalog.enter(scope);
  if (status == DbStatus::Ok) status = catalog.define(kind, schema && scope.object.empty() ? scope.schema : scope.object, out);
  if (status != DbStatus::Ok) [[unlikely]] out->clear();
  return status;
}

bool OracleConnection::select_statement(DbObjectKind kind, const DbScope& scope, uint32_t limit, String* out) const {
  if (kind != DbObjectKind::Table && kind != DbObjectKind::View && kind != DbObjectKind::MaterializedView) return false;
  out->clear();
  Text text(out);
  text << "SELECT * FROM ";
  if (!scope.schema.empty()) text.name(scope.schema) << ".";
  text.name(scope.object) << " FETCH FIRST " << int64_t{limit} << " ROWS ONLY";
  return text.ok();
}

}  // namespace database::oracle
