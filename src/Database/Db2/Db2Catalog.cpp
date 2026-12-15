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

// What there is in a database of Db2 for Linux, UNIX and Windows, from its SYSCAT views (as they are since 10.5), and the statements that make its objects:
// kept by the server for views, routines and triggers, put together from the same views for the rest.
#include "Database/Db2/Db2Connection.hpp"
#include "Utility/Move.hpp"

namespace database::db2 {

namespace {

constexpr DbObjectKind kObjects[] = {DbObjectKind::Table, DbObjectKind::View, DbObjectKind::MaterializedView, DbObjectKind::Procedure, DbObjectKind::Function, DbObjectKind::Sequence, DbObjectKind::Type};
constexpr DbObjectKind kTableParts[] = {DbObjectKind::Column, DbObjectKind::Key, DbObjectKind::ForeignKey, DbObjectKind::Index, DbObjectKind::Trigger};
constexpr StringView kNone = StringView();

int64_t number(const IResultSet& rows, uint64_t row, uint32_t column) {
  int64_t v = 0;
  (void)rows.get_int(row, column, &v);   // (0 for NULL)
  return v;
}
// The catalog keeps what it knows as letters.
bool is(const IResultSet& rows, uint64_t row, uint32_t column, const char* letter) { return rows.text(row, column).equals(letter); }

// The row behind the ones that, like `row`, have its text in column 0: what belongs to one index or constraint, a row for each of its columns.
uint64_t group_end(const IResultSet& rows, uint64_t row) {
  const StringView name = rows.text(row, 0);
  while (row < rows.row_count() && rows.text(row, 0).equals(name)) ++row;
  return row;
}

// The names that Db2 gives to constraints that have none: SQL and 15 digits. They cannot be given again.
bool is_made_up(StringView name) {
  if (!name.starts_with("SQL") || name.size() != 18) return false;
  for (const char c : name.substr(3))
    if (static_cast<uint32_t>(c - '0') >= 10) return false;
  return true;
}

// The seven columns of a query that a type takes, from `p`: schema, name, length, scale, code page, string units and length in those.
#define TCOS_TYPE_OF(p) "RTRIM(" p ".TYPESCHEMA), " p ".TYPENAME, " p ".LENGTH, " p ".SCALE, " p ".CODEPAGE, " p ".TYPESTRINGUNITS, " p ".STRINGUNITSLENGTH"
constexpr uint32_t kTypeColumns = 7;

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
  Text& name(StringView text) {   // "name"
    ok_ = append_identifier(out_, SqlDialect::Db2, text) && ok_;
    return *this;
  }
  Text& name(StringView schema, StringView text) { return name(schema) << ".", name(text); }
  Text& literal(StringView text) {
    ok_ = append_literal(out_, SqlDialect::Db2, text) && ok_;
    return *this;
  }
  // A name for a statement, or for people.
  Text& name_if(bool quoted, StringView text) { return quoted ? name(text) : *this << text; }

  // A type from the columns of TCOS_TYPE_OF, as it is written in a statement.
  Text& type(const IResultSet& rows, uint64_t row, uint32_t at, bool quoted) {
    const StringView schema = rows.text(row, at), type = rows.text(row, at + 1);
    const int64_t length = number(rows, row, at + 2), scale = number(rows, row, at + 3);
    if (!schema.equals("SYSIBM")) return name_if(quoted, schema) << ".", name_if(quoted, type);
    if (type.equals("DECIMAL")) return *this << "DECIMAL(" << length << "," << scale << ")";
    if (type.equals("DECFLOAT")) return *this << (length == 8 ? "DECFLOAT(16)" : "DECFLOAT(34)");
    if (type.equals("TIMESTAMP")) {
      *this << "TIMESTAMP";
      return scale == 6 ? *this : *this << "(" << scale << ")";
    }
    const bool characters = type.equals("CHARACTER") || type.equals("VARCHAR");
    if (characters || type.ends_with("GRAPHIC") || type.ends_with("CLOB") || type.ends_with("BINARY") || type.equals("BLOB")) {
      *this << (type.equals("CHARACTER") ? StringView("CHAR") : type);
      if (!type.starts_with("LONG")) {
        const bool units = rows.text(row, at + 5).equals("CODEUNITS32") && !rows.is_null(row, at + 6);
        *this << "(" << (units ? number(rows, row, at + 6) : length) << (units ? " CODEUNITS32)" : ")");
      }
      return characters && number(rows, row, at + 4) == 0 ? *this << " FOR BIT DATA" : *this;
    }
    return *this << type;
  }

 private:
  String* out_;
  bool ok_ = true;
};

// The columns of an indexes query.
enum : uint32_t { kIndexName, kIndexSchema, kIndexUnique, kIndexType, kIndexNullKeys, kIndexReverse, kIndexFree, kIndexCompressed, kIndexRemarks, kIndexColumn, kIndexOrder, kIndexText };
// The columns of a constraints query.
enum : uint32_t { kKeyName, kKeyType, kKeyEnforced, kKeyOptimized, kKeyOverlaps, kKeyColumn };
// The columns of a foreign keys query.
enum : uint32_t { kForeignName, kForeignSchema, kForeignTable, kForeignDelete, kForeignUpdate, kForeignEnforced, kForeignOptimized, kForeignColumn, kForeignReferenced };

// "(a, b DESC)" of the rows [first, end) of an index: its own columns, or the ones it only includes.
void index_columns(Text& out, const IResultSet& rows, uint64_t first, uint64_t end, bool included, bool quoted) {
  static constexpr struct { const char* letter; const char* words; } kOrders[] = {{"D", " DESC"}, {"R", " RANDOM"}};
  const char* separator = "(";
  for (uint64_t r = first; r < end; ++r) {
    if (rows.is_null(r, kIndexColumn) || is(rows, r, kIndexOrder, "I") != included) continue;
    out << separator;
    if (!rows.is_null(r, kIndexText)) out << rows.text(r, kIndexText);   // (an index on an expression)
    else out.name_if(quoted, rows.text(r, kIndexColumn));
    for (const auto& order : kOrders)
      if (is(rows, r, kIndexOrder, order.letter)) out << order.words;
    separator = ", ";
  }
  out << (separator[0] == '(' ? "()" : ")");
}
bool includes_columns(const IResultSet& rows, uint64_t first, uint64_t end) {
  for (uint64_t r = first; r < end; ++r)
    if (is(rows, r, kIndexOrder, "I")) return true;
  return false;
}

// `table` is the quoted name of what the index is on.
void create_index(Text& out, const IResultSet& rows, uint64_t first, uint64_t end, StringView table) {
  constexpr int64_t kUsualFree = 10;
  const StringView type = rows.text(first, kIndexType);
  if (!type.equals("REG") && !type.equals("CLUS")) {
    (out << "-- the index ").name(rows.text(first, kIndexSchema), rows.text(first, kIndexName)) << " is of the type " << type << ", which has statements of its own\n";
    return;
  }
  (out << "CREATE " << (is(rows, first, kIndexUnique, "D") ? "INDEX " : "UNIQUE INDEX ")).name(rows.text(first, kIndexSchema), rows.text(first, kIndexName)) << " ON " << table << " ";
  index_columns(out, rows, first, end, false, true);
  if (includes_columns(rows, first, end)) index_columns(out << " INCLUDE ", rows, first, end, true, true);
  if (type.equals("CLUS")) out << " CLUSTER";
  if (const int64_t free = number(rows, first, kIndexFree); free >= 0 && free != kUsualFree) out << " PCTFREE " << free;
  if (is(rows, first, kIndexReverse, "N")) out << " DISALLOW REVERSE SCANS";
  if (is(rows, first, kIndexCompressed, "Y")) out << " COMPRESS YES";
  if (is(rows, first, kIndexNullKeys, "N")) out << " EXCLUDE NULL KEYS";
  out << ";\n";
  if (!rows.text(first, kIndexRemarks).empty()) ((out << "COMMENT ON INDEX ").name(rows.text(first, kIndexSchema), rows.text(first, kIndexName)) << " IS ").literal(rows.text(first, kIndexRemarks)) << ";\n";
}

void constraint_name(Text& out, StringView name) {
  if (!is_made_up(name)) (out << "CONSTRAINT ").name(name) << " ";
}
void enforcement(Text& out, const IResultSet& rows, uint64_t row, uint32_t enforced, uint32_t optimized) {
  if (is(rows, row, enforced, "N")) out << " NOT ENFORCED";
  if (is(rows, row, optimized, "N")) out << " DISABLE QUERY OPTIMIZATION";
}

// "CONSTRAINT "PK" PRIMARY KEY ("ID")", or, for people, "PRIMARY KEY (ID)".
void key_constraint(Text& out, const IResultSet& rows, uint64_t first, uint64_t end, bool statement) {
  if (statement) constraint_name(out, rows.text(first, kKeyName));
  out << (is(rows, first, kKeyType, "P") ? "PRIMARY KEY (" : "UNIQUE (");
  for (uint64_t r = first; r < end; ++r) (out << (r == first ? "" : ", ")).name_if(statement, rows.text(r, kKeyColumn));
  out << (is(rows, first, kKeyOverlaps, "O") ? ", BUSINESS_TIME WITHOUT OVERLAPS)" : ")");
  enforcement(out, rows, first, kKeyEnforced, kKeyOptimized);
}

// "FOREIGN KEY ("A") REFERENCES "S"."T" ("ID") ON DELETE CASCADE", or, for people, "(A) REFERENCES S.T (ID) ON DELETE CASCADE".
void foreign_key(Text& out, const IResultSet& rows, uint64_t first, uint64_t end, bool statement) {
  static constexpr struct { const char* letter; const char* words; } kActions[] = {{"C", "CASCADE"}, {"N", "SET NULL"}, {"R", "RESTRICT"}};   // (A: NO ACTION)
  if (statement) constraint_name(out, rows.text(first, kForeignName)), out << "FOREIGN KEY ";
  const auto columns = [&](uint32_t which) {
    for (uint64_t r = first; r < end; ++r) (out << (r == first ? "(" : ", ")).name_if(statement, rows.text(r, which));
    out << ")";
  };
  columns(kForeignColumn);
  (out << " REFERENCES ").name_if(statement, rows.text(first, kForeignSchema)) << ".";
  out.name_if(statement, rows.text(first, kForeignTable)) << " ";
  columns(kForeignReferenced);
  for (const auto& action : kActions) {
    if (is(rows, first, kForeignDelete, action.letter)) out << " ON DELETE " << action.words;
    if (is(rows, first, kForeignUpdate, action.letter)) out << " ON UPDATE " << action.words;
  }
  enforcement(out, rows, first, kForeignEnforced, kForeignOptimized);
}

// " START WITH 1 INCREMENT BY 1 ..." from eight columns: start, increment, smallest, largest, cycle, cache, order.
void counter(Text& out, const IResultSet& rows, uint64_t row, uint32_t at) {
  out << "START WITH " << rows.text(row, at) << " INCREMENT BY " << rows.text(row, at + 1) << " MINVALUE " << rows.text(row, at + 2) << " MAXVALUE " << rows.text(row, at + 3)
      << (is(rows, row, at + 4, "Y") ? " CYCLE" : " NO CYCLE");
  if (const int64_t cache = number(rows, row, at + 5); cache > 1) out << " CACHE " << cache;
  else out << " NO CACHE";
  out << (is(rows, row, at + 6, "Y") ? " ORDER" : " NO ORDER");
}
#define TCOS_COUNTER_OF(p) p ".\"START\", " p ".\"INCREMENT\", " p ".\"MINVALUE\", " p ".\"MAXVALUE\", " p ".\"CYCLE\", " p ".\"CACHE\", " p ".\"ORDER\""

}  // namespace

// One question to the catalog, about one schema.
class Db2Connection::Catalog {
 public:
  explicit Catalog(Db2Connection& connection) : c_(connection), a_(connection.allocator_), schema_(a_) {}

  DbStatus enter(const DbScope& scope, bool needs_schema) {
    if (!c_.open_) return c_.refuse(DbStatus::Closed, "the connection is closed");
    if (c_.server_.product != Product::Luw) [[unlikely]]
      return c_.refuse(DbStatus::NotSupported, "what is in the database can only be listed for Db2 for Linux, UNIX and Windows: this server keeps it in other tables");
    if (!scope.database.empty() && !scope.database.equals_ignore_case(c_.database_.view())) [[unlikely]]
      return c_.refuse(DbStatus::NotSupported, "a connection to Db2 is to one database: connect to that one");
    if (!needs_schema) return DbStatus::Ok;
    if (!scope.schema.empty()) return schema_.assign(scope.schema) ? DbStatus::Ok : c_.no_memory();
    String database(a_);
    return c_.current_scope(&database, &schema_);
  }
  DbStatus list(DbObjectKind kind, StringView object, DbObjectList* out);
  DbStatus define(DbObjectKind kind, StringView object, String* out);

 private:
  using Rows = UniquePointer<IResultSet>;
  DbStatus ask(StringView sql, ArrayView<const DbParam> params, Rows* rows) {
    const DbStatus status = c_.execute(sql, params, rows);
    if (status == DbStatus::Ok && !*rows) [[unlikely]] return c_.no_memory();
    return status;
  }
  // With the schema as the first parameter, and `name` (if it is not empty) as the second.
  DbStatus ask_in_schema(StringView sql, StringView name, Rows* rows) {
    const DbParam params[] = {DbParam::from_text(schema_.view()), DbParam::from_text(name)};
    return ask(sql, ArrayView<const DbParam>(params, name.empty() ? 1 : 2), rows);
  }
  // Columns of `table` in a query that has "... = ?" for the table, or else for the name of one part.
  DbStatus load_indexes(StringView table, StringView index, Rows* rows);
  DbStatus load_keys(StringView table, Rows* rows);
  DbStatus load_checks(StringView table, Rows* rows);
  DbStatus load_foreign_keys(StringView table, Rows* rows);
  DbObject* add(DbObjectList* out, DbObjectKind kind, StringView name);
  DbStatus list_simple(DbObjectKind kind, StringView sql, bool in_schema, DbObjectList* out);
  DbStatus list_routines(DbObjectKind kind, DbObjectList* out);
  DbStatus list_types(DbObjectList* out);
  DbStatus list_columns(StringView table, DbObjectList* out);
  DbStatus list_parts(DbObjectKind kind, StringView table, DbObjectList* out);
  DbStatus list_triggers(StringView table, DbObjectList* out);

  DbStatus missing() { return c_.refuse(DbStatus::InvalidArgument, "there is no such object, or you may not see it"); }
  DbStatus finish(const Text& text) { return text.ok() ? DbStatus::Ok : c_.no_memory(); }
  DbStatus define_stored(StringView sql, StringView name, String* out);
  DbStatus define_routine(DbObjectKind kind, StringView name, String* out);
  DbStatus define_table(StringView name, String* out);
  DbStatus define_sequence(StringView name, String* out);
  DbStatus define_type(StringView name, String* out);
  DbStatus define_constraint(StringView name, String* out);
  DbStatus define_indexes(StringView name, String* out);
  DbStatus define_schema(StringView name, String* out);
  DbStatus write_columns(Text& out, const IResultSet& rows);

  // The columns of a routines query: a row for each parameter. (The specific name comes first: it is what they are grouped by.)
  enum : uint32_t { kSpecific, kRoutineName, kRoutineKind, kRoutineLanguage, kRoutineOrigin, kRoutineRemarks, kParameterName, kParameterType };
  DbStatus load_routines(DbObjectKind kind, StringView name, Rows* rows);
  // "ADD(INTEGER, INTEGER)"
  static void routine_name(Text& out, const IResultSet& rows, uint64_t first, uint64_t end);

  Db2Connection& c_;
  allocators::IAllocator& a_;
  String schema_;
};

// --- Questions

DbStatus Db2Connection::Catalog::load_indexes(StringView table, StringView index, Rows* rows) {
  String sql(a_);
  if (!sql.append("SELECT I.INDNAME, RTRIM(I.INDSCHEMA), I.UNIQUERULE, RTRIM(I.INDEXTYPE), I.NULLKEYS, I.REVERSE_SCANS, I.PCTFREE, I.COMPRESSION, I.REMARKS, C.COLNAME, C.COLORDER, C.TEXT, "
                  "RTRIM(I.TABSCHEMA), I.TABNAME FROM SYSCAT.INDEXES I LEFT JOIN SYSCAT.INDEXCOLUSE C ON C.INDSCHEMA = I.INDSCHEMA AND C.INDNAME = I.INDNAME WHERE ") ||
      !sql.append(index.empty() ? "I.TABSCHEMA = ? AND I.TABNAME = ?" : "I.INDSCHEMA = ? AND I.INDNAME = ?") ||
      // (Those that keys need are there because of them, and those of blocks, regions and paths because of the table.)
      !sql.append(index.empty() ? " AND I.UNIQUERULE <> 'P' AND I.SYSTEM_REQUIRED = 0" : "") ||
      !sql.append(" AND I.INDEXTYPE IN ('REG', 'CLUS', 'XVIL', 'TEXT') ORDER BY I.INDNAME, I.INDSCHEMA, C.COLSEQ")) [[unlikely]]
    return c_.no_memory();
  return ask_in_schema(sql.view(), index.empty() ? table : index, rows);
}

DbStatus Db2Connection::Catalog::load_keys(StringView table, Rows* rows) {
  // The columns of a period that may not overlap count as columns of the key, but are written as BUSINESS_TIME.
  return ask_in_schema(
      "SELECT K.CONSTNAME, K.TYPE, K.ENFORCED, K.ENABLEQUERYOPT, K.PERIODPOLICY, U.COLNAME FROM SYSCAT.TABCONST K JOIN SYSCAT.KEYCOLUSE U ON U.CONSTNAME = K.CONSTNAME AND U.TABSCHEMA = K.TABSCHEMA "
      "AND U.TABNAME = K.TABNAME LEFT JOIN SYSCAT.PERIODS P ON P.TABSCHEMA = K.TABSCHEMA AND P.TABNAME = K.TABNAME AND P.PERIODNAME = K.PERIODNAME WHERE K.TABSCHEMA = ? AND K.TABNAME = ? "
      "AND K.TYPE IN ('P', 'U') AND (P.PERIODNAME IS NULL OR U.COLNAME NOT IN (P.BEGINCOLNAME, P.ENDCOLNAME)) ORDER BY CASE K.TYPE WHEN 'P' THEN 0 ELSE 1 END, K.CONSTNAME, U.COLSEQ",
      table, rows);
}

DbStatus Db2Connection::Catalog::load_checks(StringView table, Rows* rows) {
  return ask_in_schema(
      "SELECT C.CONSTNAME, C.TEXT, K.ENFORCED, K.ENABLEQUERYOPT FROM SYSCAT.CHECKS C JOIN SYSCAT.TABCONST K ON K.CONSTNAME = C.CONSTNAME AND K.TABSCHEMA = C.TABSCHEMA AND K.TABNAME = C.TABNAME "
      "WHERE C.TABSCHEMA = ? AND C.TABNAME = ? AND C.TYPE = 'C' ORDER BY C.CONSTNAME",
      table, rows);
}

DbStatus Db2Connection::Catalog::load_foreign_keys(StringView table, Rows* rows) {
  return ask_in_schema(
      "SELECT R.CONSTNAME, RTRIM(R.REFTABSCHEMA), R.REFTABNAME, R.DELETERULE, R.UPDATERULE, K.ENFORCED, K.ENABLEQUERYOPT, F.COLNAME, P.COLNAME FROM SYSCAT.REFERENCES R "
      "JOIN SYSCAT.TABCONST K ON K.CONSTNAME = R.CONSTNAME AND K.TABSCHEMA = R.TABSCHEMA AND K.TABNAME = R.TABNAME "
      "JOIN SYSCAT.KEYCOLUSE F ON F.CONSTNAME = R.CONSTNAME AND F.TABSCHEMA = R.TABSCHEMA AND F.TABNAME = R.TABNAME "
      "JOIN SYSCAT.KEYCOLUSE P ON P.CONSTNAME = R.REFKEYNAME AND P.TABSCHEMA = R.REFTABSCHEMA AND P.TABNAME = R.REFTABNAME AND P.COLSEQ = F.COLSEQ "
      "WHERE R.TABSCHEMA = ? AND R.TABNAME = ? ORDER BY R.CONSTNAME, F.COLSEQ",
      table, rows);
}

DbStatus Db2Connection::Catalog::load_routines(DbObjectKind kind, StringView name, Rows* rows) {
  String sql(a_);
  if (!sql.append("SELECT R.SPECIFICNAME, R.ROUTINENAME, R.FUNCTIONTYPE, RTRIM(R.LANGUAGE), R.ORIGIN, R.REMARKS, P.PARMNAME, " TCOS_TYPE_OF("P") " FROM SYSCAT.ROUTINES R LEFT JOIN SYSCAT.ROUTINEPARMS P "
                  "ON P.ROUTINESCHEMA = R.ROUTINESCHEMA AND P.SPECIFICNAME = R.SPECIFICNAME AND P.ROUTINEMODULEID IS NULL AND P.ROWTYPE IN ('P', 'B', 'O') "
                  "WHERE R.ROUTINESCHEMA = ? AND R.ROUTINEMODULEID IS NULL AND R.ROUTINETYPE = ") ||
      !sql.append(kind == DbObjectKind::Procedure ? "'P'" : "'F'") ||
      !sql.append(name.empty() ? "" : " AND LOCATE(R.ROUTINENAME, CAST(? AS VARCHAR(4000))) = 1") ||   // (it has the types of its arguments behind it)
      !sql.append(" ORDER BY R.ROUTINENAME, R.SPECIFICNAME, P.ORDINAL")) [[unlikely]]
    return c_.no_memory();
  return ask_in_schema(sql.view(), name, rows);
}

void Db2Connection::Catalog::routine_name(Text& out, const IResultSet& rows, uint64_t first, uint64_t end) {
  out << rows.text(first, kRoutineName) << "(";
  for (uint64_t r = first; r < end && !rows.is_null(r, kParameterType + 1); ++r) (out << (r == first ? "" : ", ")).type(rows, r, kParameterType, false);
  out << ")";
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Lists

DbObject* Db2Connection::Catalog::add(DbObjectList* out, DbObjectKind kind, StringView name) {
  DbObject object(a_);
  object.kind = kind;
  if (!object.name.assign(name) || !out->push_back(util::move(object))) [[unlikely]] return nullptr;
  return &(*out)[out->count() - 1];
}

DbStatus Db2Connection::Catalog::list(DbObjectKind kind, StringView object, DbObjectList* out) {
  switch (kind) {
    case DbObjectKind::Schema:   // (Db2 allows nobody else to have schemas that begin with SYS)
      return list_simple(kind, "SELECT RTRIM(S.SCHEMANAME), '', S.REMARKS, CASE WHEN S.SCHEMANAME LIKE 'SYS%' OR S.SCHEMANAME IN ('NULLID', 'SQLJ', 'ERRADMIN') THEN 1 ELSE 0 END "
                         "FROM SYSCAT.SCHEMATA S ORDER BY S.SCHEMANAME", false, out);
    case DbObjectKind::Table:
      return list_simple(kind, "SELECT T.TABNAME, CASE T.TYPE WHEN 'A' THEN 'alias of ' || RTRIM(T.BASE_TABSCHEMA) || '.' || T.BASE_TABNAME WHEN 'G' THEN 'temporary' WHEN 'H' THEN 'hierarchy' "
                         "WHEN 'L' THEN 'detached' WHEN 'N' THEN 'nickname' WHEN 'U' THEN 'typed' ELSE '' END, T.REMARKS, CASE T.OWNERTYPE WHEN 'S' THEN 1 ELSE 0 END FROM SYSCAT.TABLES T "
                         "WHERE T.TABSCHEMA = ? AND T.TYPE IN ('A', 'G', 'H', 'L', 'N', 'T', 'U') ORDER BY T.TABNAME", true, out);
    case DbObjectKind::View:
      return list_simple(kind, "SELECT T.TABNAME, CASE T.STATUS WHEN 'X' THEN 'inoperative' ELSE '' END, T.REMARKS, CASE T.OWNERTYPE WHEN 'S' THEN 1 ELSE 0 END FROM SYSCAT.TABLES T "
                         "WHERE T.TABSCHEMA = ? AND T.TYPE IN ('V', 'W') ORDER BY T.TABNAME", true, out);
    case DbObjectKind::MaterializedView:
      return list_simple(kind, "SELECT T.TABNAME, CASE T.REFRESH WHEN 'D' THEN 'refresh deferred' WHEN 'I' THEN 'refresh immediate' ELSE '' END, T.REMARKS, CASE T.OWNERTYPE WHEN 'S' THEN 1 ELSE 0 END "
                         "FROM SYSCAT.TABLES T WHERE T.TABSCHEMA = ? AND T.TYPE = 'S' ORDER BY T.TABNAME", true, out);
    case DbObjectKind::Sequence:   // (I: those behind identity columns)
      return list_simple(kind, "SELECT Q.SEQNAME, CASE WHEN Q.SEQTYPE = 'A' THEN 'alias of ' || RTRIM(Q.BASE_SEQSCHEMA) || '.' || Q.BASE_SEQNAME WHEN Q.\"PRECISION\" = 5 THEN 'SMALLINT' "
                         "WHEN Q.\"PRECISION\" = 10 THEN 'INTEGER' WHEN Q.\"PRECISION\" = 19 THEN 'BIGINT' ELSE 'DECIMAL(' || RTRIM(CHAR(Q.\"PRECISION\")) || ',0)' END, Q.REMARKS, "
                         "CASE Q.OWNERTYPE WHEN 'S' THEN 1 ELSE 0 END FROM SYSCAT.SEQUENCES Q WHERE Q.SEQSCHEMA = ? AND Q.SEQTYPE IN ('S', 'A') ORDER BY Q.SEQNAME", true, out);
    case DbObjectKind::Function:
    case DbObjectKind::Procedure: return list_routines(kind, out);
    case DbObjectKind::Type: return list_types(out);
    case DbObjectKind::Trigger: return list_triggers(object, out);
    case DbObjectKind::Column:
    case DbObjectKind::Key:
    case DbObjectKind::ForeignKey:
    case DbObjectKind::Index:
      if (object.empty()) [[unlikely]] return c_.refuse(DbStatus::InvalidArgument, "of which table?");
      return kind == DbObjectKind::Column ? list_columns(object, out) : list_parts(kind, object, out);
    default: return c_.refuse(DbStatus::NotSupported, "Db2 has no such objects");
  }
}

// A query that gives: name, detail, comment, whether it is the server's own.
DbStatus Db2Connection::Catalog::list_simple(DbObjectKind kind, StringView sql, bool in_schema, DbObjectList* out) {
  Rows rows;
  const DbStatus status = in_schema ? ask_in_schema(sql, kNone, &rows) : ask(sql, ArrayView<const DbParam>(), &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  for (uint64_t r = 0; r < rows->row_count(); ++r) {
    DbObject* o = add(out, kind, rows->text(r, 0));
    if (!o || !o->detail.assign(rows->text(r, 1)) || !o->comment.assign(rows->text(r, 2))) [[unlikely]] return c_.no_memory();
    o->system = number(*rows, r, 3) != 0;
  }
  return DbStatus::Ok;
}

DbStatus Db2Connection::Catalog::list_routines(DbObjectKind kind, DbObjectList* out) {
  Rows rows;
  const DbStatus status = load_routines(kind, kNone, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  for (uint64_t r = 0; r < rows->row_count();) {
    const uint64_t first = r, end = r = group_end(*rows, r);
    DbObject* o = add(out, kind, kNone);
    if (!o || !o->comment.assign(rows->text(first, kRoutineRemarks))) [[unlikely]] return c_.no_memory();
    Text name(&o->name), detail(&o->detail);
    routine_name(name, *rows, first, end);
    const StringView language = rows->text(first, kRoutineLanguage), type = rows->text(first, kRoutineKind);
    if (kind == DbObjectKind::Function) detail << (type.equals("T") ? "table" : type.equals("R") ? "row" : type.equals("C") ? "aggregate" : "scalar");
    if (!language.empty() && !language.equals("SQL")) detail << (o->detail.empty() ? "" : ", ") << language;
    const StringView origin = rows->text(first, kRoutineOrigin);
    o->system = origin.equals("B") || origin.equals("S") || origin.equals("T");
    if (!name.ok() || !detail.ok()) [[unlikely]] return c_.no_memory();
  }
  return DbStatus::Ok;
}

DbStatus Db2Connection::Catalog::list_types(DbObjectList* out) {
  Rows rows;
  const DbStatus status = ask_in_schema(
      "SELECT T.TYPENAME, T.METATYPE, T.REMARKS, T.OWNERTYPE, RTRIM(T.SOURCESCHEMA), T.SOURCENAME, T.LENGTH, T.SCALE, T.CODEPAGE, T.TYPESTRINGUNITS, T.STRINGUNITSLENGTH FROM SYSCAT.DATATYPES T "
      "WHERE T.TYPESCHEMA = ? AND T.TYPEMODULENAME IS NULL AND T.METATYPE <> 'S' ORDER BY T.TYPENAME",
      kNone, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  static constexpr struct { const char* letter; const char* words; } kMetaTypes[] = {{"A", "array of "}, {"L", "associative array of "}, {"C", "cursor"}, {"F", "row"}, {"R", "structured"}};
  for (uint64_t r = 0; r < rows->row_count(); ++r) {
    DbObject* o = add(out, DbObjectKind::Type, rows->text(r, 0));
    if (!o || !o->comment.assign(rows->text(r, 2))) [[unlikely]] return c_.no_memory();
    o->system = is(*rows, r, 3, "S");
    Text detail(&o->detail);
    for (const auto& t : kMetaTypes)
      if (is(*rows, r, 1, t.letter)) detail << t.words;
    if (is(*rows, r, 1, "T") || is(*rows, r, 1, "A") || is(*rows, r, 1, "L")) detail.type(*rows, r, 4, false);
    if (!detail.ok()) [[unlikely]] return c_.no_memory();
  }
  return DbStatus::Ok;
}

DbStatus Db2Connection::Catalog::list_columns(StringView table, DbObjectList* out) {
  Rows rows;
  const DbStatus status = ask_in_schema("SELECT C.COLNAME, " TCOS_TYPE_OF("C") ", C.\"NULLS\", C.KEYSEQ, C.REMARKS FROM SYSCAT.COLUMNS C WHERE C.TABSCHEMA = ? AND C.TABNAME = ? ORDER BY C.COLNO", table, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  for (uint64_t r = 0; r < rows->row_count(); ++r) {
    DbObject* o = add(out, DbObjectKind::Column, rows->text(r, 0));
    if (!o || !Text(&o->detail).type(*rows, r, 1, false).ok() || !o->comment.assign(rows->text(r, kTypeColumns + 3))) [[unlikely]] return c_.no_memory();
    o->nullable = !is(*rows, r, kTypeColumns + 1, "N");
    o->primary_key = number(*rows, r, kTypeColumns + 2) > 0;
  }
  return DbStatus::Ok;
}

DbStatus Db2Connection::Catalog::list_parts(DbObjectKind kind, StringView table, DbObjectList* out) {
  Rows rows;
  DbStatus status = kind == DbObjectKind::Key ? load_keys(table, &rows) : kind == DbObjectKind::ForeignKey ? load_foreign_keys(table, &rows) : load_indexes(table, kNone, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  for (uint64_t r = 0; r < rows->row_count();) {
    const uint64_t first = r, end = r = group_end(*rows, r);
    DbObject* o = add(out, kind, rows->text(first, 0));
    if (!o) [[unlikely]] return c_.no_memory();
    Text detail(&o->detail);
    if (kind == DbObjectKind::Key) {
      key_constraint(detail, *rows, first, end, false);
    } else if (kind == DbObjectKind::ForeignKey) {
      foreign_key(detail, *rows, first, end, false);
    } else {
      if (is(*rows, first, kIndexUnique, "U")) detail << "unique ";
      if (is(*rows, first, kIndexType, "CLUS")) detail << "clustering ";
      else if (!is(*rows, first, kIndexType, "REG")) detail << rows->text(first, kIndexType) << " ";
      index_columns(detail, *rows, first, end, false, false);
      if (includes_columns(*rows, first, end)) index_columns(detail << " include ", *rows, first, end, true, false);
      if (!o->comment.assign(rows->text(first, kIndexRemarks))) [[unlikely]] return c_.no_memory();
    }
    if (!detail.ok()) [[unlikely]] return c_.no_memory();
  }
  if (kind != DbObjectKind::Key) return DbStatus::Ok;
  status = load_checks(table, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  for (uint64_t r = 0; r < rows->row_count(); ++r) {
    DbObject* o = add(out, kind, rows->text(r, 0));
    if (!o) [[unlikely]] return c_.no_memory();
    Text detail(&o->detail);
    detail << "CHECK (" << rows->text(r, 1) << ")";
    enforcement(detail, *rows, r, 2, 3);
    if (!detail.ok()) [[unlikely]] return c_.no_memory();
  }
  return DbStatus::Ok;
}

// The triggers of one table, or all in the schema.
DbStatus Db2Connection::Catalog::list_triggers(StringView table, DbObjectList* out) {
  String sql(a_);
  if (!sql.append("SELECT G.TRIGNAME, CASE G.TRIGTIME WHEN 'A' THEN 'AFTER' WHEN 'B' THEN 'BEFORE' ELSE 'INSTEAD OF' END || SUBSTR(CASE G.EVENTINSERT WHEN 'Y' THEN ', INSERT' ELSE '' END || "
                  "CASE G.EVENTUPDATE WHEN 'Y' THEN ', UPDATE' ELSE '' END || CASE G.EVENTDELETE WHEN 'Y' THEN ', DELETE' ELSE '' END || '  ', 2) || CASE G.GRANULARITY WHEN 'R' THEN 'FOR EACH ROW' "
                  "ELSE 'FOR EACH STATEMENT' END, G.REMARKS, CASE G.OWNERTYPE WHEN 'S' THEN 1 ELSE 0 END FROM SYSCAT.TRIGGERS G WHERE ") ||
      !sql.append(table.empty() ? "G.TRIGSCHEMA = ?" : "G.TABSCHEMA = ? AND G.TABNAME = ?") || !sql.append(" ORDER BY G.TRIGNAME")) [[unlikely]]
    return c_.no_memory();
  Rows rows;
  const DbStatus status = ask_in_schema(sql.view(), table, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  for (uint64_t r = 0; r < rows->row_count(); ++r) {
    DbObject* o = add(out, DbObjectKind::Trigger, rows->text(r, 0));
    if (!o || !o->detail.assign(rows->text(r, 1)) || !o->comment.assign(rows->text(r, 2))) [[unlikely]] return c_.no_memory();
    o->system = number(*rows, r, 3) != 0;
  }
  return DbStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Definitions

DbStatus Db2Connection::Catalog::define(DbObjectKind kind, StringView object, String* out) {
  if (object.empty()) [[unlikely]] return c_.refuse(DbStatus::InvalidArgument, "of which object?");
  switch (kind) {
    case DbObjectKind::View:
    case DbObjectKind::MaterializedView: return define_stored("SELECT V.TEXT FROM SYSCAT.VIEWS V WHERE V.VIEWSCHEMA = ? AND V.VIEWNAME = ?", object, out);
    case DbObjectKind::Trigger: return define_stored("SELECT G.TEXT FROM SYSCAT.TRIGGERS G WHERE G.TRIGSCHEMA = ? AND G.TRIGNAME = ?", object, out);
    case DbObjectKind::Function:
    case DbObjectKind::Procedure: return define_routine(kind, object, out);
    case DbObjectKind::Table: return define_table(object, out);
    case DbObjectKind::Sequence: return define_sequence(object, out);
    case DbObjectKind::Type: return define_type(object, out);
    case DbObjectKind::Key:
    case DbObjectKind::ForeignKey: return define_constraint(object, out);
    case DbObjectKind::Index: return define_indexes(object, out);
    case DbObjectKind::Schema: return define_schema(object, out);
    default: return c_.refuse(DbStatus::NotSupported, "there is no statement that makes only this");
  }
}

// The text that the server has kept.
DbStatus Db2Connection::Catalog::define_stored(StringView sql, StringView name, String* out) {
  Rows rows;
  const DbStatus status = ask_in_schema(sql, name, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  if (rows->row_count() == 0) [[unlikely]] return missing();
  if (rows->is_null(0, 0)) [[unlikely]] return c_.refuse(DbStatus::NotSupported, "the server has not kept the text of this object");
  return out->append(rows->text(0, 0)) ? DbStatus::Ok : c_.no_memory();
}

DbStatus Db2Connection::Catalog::define_routine(DbObjectKind kind, StringView name, String* out) {
  Rows rows;
  DbStatus status = load_routines(kind, name, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  // By its full name, or without the arguments when there is only one of that name.
  String full(a_);
  uint64_t found = 0, with_name = 0, exact = rows->row_count();
  for (uint64_t r = 0; r < rows->row_count(); r = group_end(*rows, r)) {
    full.clear();
    Text text(&full);
    routine_name(text, *rows, r, group_end(*rows, r));
    if (!text.ok()) [[unlikely]] return c_.no_memory();
    if (full.equals(name)) exact = r;
    if (rows->text(r, kRoutineName).equals(name)) found = r, ++with_name;
  }
  if (exact < rows->row_count()) found = exact;
  else if (with_name > 1) [[unlikely]] return c_.refuse(DbStatus::InvalidArgument, "there are several of that name: which one is told by the types of its arguments");
  else if (with_name == 0) [[unlikely]] return missing();
  if (!rows->text(found, kRoutineLanguage).equals("SQL")) [[unlikely]] return c_.refuse(DbStatus::NotSupported, "the server has no text of this routine: it is not written in SQL");
  return define_stored("SELECT R.TEXT FROM SYSCAT.ROUTINES R WHERE R.ROUTINESCHEMA = ? AND R.SPECIFICNAME = ? AND R.ROUTINEMODULEID IS NULL", rows->text(found, kSpecific), out);
}

namespace {
// The columns of the query about a table's columns.
enum : uint32_t { kColumnName, kColumnType, kColumnNulls = kColumnType + kTypeColumns, kColumnDefault, kColumnHidden, kColumnIdentity, kColumnGenerated, kColumnText, kColumnRowChange, kColumnRowBegin,
                  kColumnRowEnd, kColumnTransaction, kColumnRemarks, kColumnCounter };
}  // namespace

// The columns of a table, one to a line, without a comma behind the last.
DbStatus Db2Connection::Catalog::write_columns(Text& out, const IResultSet& rows) {
  for (uint64_t r = 0; r < rows.row_count(); ++r) {
    (out << (r ? ",\n    " : "    ")).name(rows.text(r, kColumnName)) << " ";
    out.type(rows, r, kColumnType, true);
    if (is(rows, r, kColumnNulls, "N")) out << " NOT NULL";
    const char* generated = is(rows, r, kColumnGenerated, "D") ? " GENERATED BY DEFAULT " : " GENERATED ALWAYS ";
    if (is(rows, r, kColumnIdentity, "Y")) counter(out << generated << "AS IDENTITY (", rows, r, kColumnCounter), out << ")";
    else if (is(rows, r, kColumnRowBegin, "Y")) out << generated << "AS ROW BEGIN";
    else if (is(rows, r, kColumnRowEnd, "Y")) out << generated << "AS ROW END";
    else if (is(rows, r, kColumnTransaction, "Y")) out << generated << "AS TRANSACTION START ID";
    else if (is(rows, r, kColumnRowChange, "Y")) out << generated << "FOR EACH ROW ON UPDATE AS ROW CHANGE TIMESTAMP";
    else if (!rows.is_null(r, kColumnText) && !rows.text(r, kColumnText).empty()) out << generated << rows.text(r, kColumnText);   // (with the AS)
    else if (!rows.is_null(r, kColumnDefault)) out << " DEFAULT " << rows.text(r, kColumnDefault);
    if (is(rows, r, kColumnHidden, "I")) out << " IMPLICITLY HIDDEN";
  }
  return DbStatus::Ok;
}

DbStatus Db2Connection::Catalog::define_table(StringView name, String* out) {
  Rows about, columns, keys, checks, foreign, indexes, periods;
  DbStatus status = ask_in_schema("SELECT T.TYPE, RTRIM(T.BASE_TABSCHEMA), T.BASE_TABNAME, T.TABLEORG, T.COMPRESSION, T.APPEND_MODE, T.VOLATILE, T.REMARKS FROM SYSCAT.TABLES T WHERE T.TABSCHEMA = ? AND T.TABNAME = ?",
                                  name, &about);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  if (about->row_count() == 0) [[unlikely]] return missing();
  Text text(out);
  String table(a_);
  if (!Text(&table).name(schema_.view(), name).ok()) [[unlikely]] return c_.no_memory();
  if (is(*about, 0, 0, "A")) {
    (text << "CREATE ALIAS " << table.view() << " FOR TABLE ").name(about->text(0, 1), about->text(0, 2)) << ";\n";
    return finish(text);
  }
  if (is(*about, 0, 0, "S") || is(*about, 0, 0, "V")) return define_stored("SELECT V.TEXT FROM SYSCAT.VIEWS V WHERE V.VIEWSCHEMA = ? AND V.VIEWNAME = ?", name, out);
  if (!is(*about, 0, 0, "T") && !is(*about, 0, 0, "L")) [[unlikely]] return c_.refuse(DbStatus::NotSupported, "this driver can only put together ordinary tables, not typed or temporary ones or nicknames");

  status = ask_in_schema("SELECT C.COLNAME, " TCOS_TYPE_OF("C") ", C.\"NULLS\", C.\"DEFAULT\", C.HIDDEN, C.\"IDENTITY\", C.\"GENERATED\", C.TEXT, C.ROWCHANGETIMESTAMP, C.ROWBEGIN, C.ROWEND, C.TRANSACTIONSTARTID, "
                         "C.REMARKS, " TCOS_COUNTER_OF("I") " FROM SYSCAT.COLUMNS C LEFT JOIN SYSCAT.COLIDENTATTRIBUTES I ON I.TABSCHEMA = C.TABSCHEMA AND I.TABNAME = C.TABNAME AND I.COLNAME = C.COLNAME "
                         "WHERE C.TABSCHEMA = ? AND C.TABNAME = ? ORDER BY C.COLNO", name, &columns);
  if (status == DbStatus::Ok) status = load_keys(name, &keys);
  if (status == DbStatus::Ok) status = load_checks(name, &checks);
  if (status == DbStatus::Ok) status = load_foreign_keys(name, &foreign);
  if (status == DbStatus::Ok) status = load_indexes(name, kNone, &indexes);
  if (status == DbStatus::Ok)
    status = ask_in_schema("SELECT P.PERIODNAME, P.BEGINCOLNAME, P.ENDCOLNAME, RTRIM(P.HISTORYTABSCHEMA), P.HISTORYTABNAME FROM SYSCAT.PERIODS P WHERE P.TABSCHEMA = ? AND P.TABNAME = ? ORDER BY P.PERIODNAME", name, &periods);
  if (status == DbStatus::Ok) status = write_columns(text << "CREATE TABLE " << table.view() << " (\n", *columns);
  if (status != DbStatus::Ok) [[unlikely]] return status;

  for (uint64_t r = 0; r < periods->row_count(); ++r) ((text << ",\n    PERIOD " << periods->text(r, 0) << " (").name(periods->text(r, 1)) << ", ").name(periods->text(r, 2)) << ")";
  for (uint64_t r = 0; r < keys->row_count();) {
    const uint64_t first = r, end = r = group_end(*keys, r);
    key_constraint(text << ",\n    ", *keys, first, end, true);
  }
  for (uint64_t r = 0; r < checks->row_count(); ++r) {
    constraint_name(text << ",\n    ", checks->text(r, 0));
    text << "CHECK (" << checks->text(r, 1) << ")";
    enforcement(text, *checks, r, 2, 3);
  }
  for (uint64_t r = 0; r < foreign->row_count();) {
    const uint64_t first = r, end = r = group_end(*foreign, r);
    foreign_key(text << ",\n    ", *foreign, first, end, true);
  }
  text << "\n)";
  const StringView compression = about->text(0, 4);
  if (is(*about, 0, 3, "C")) text << " ORGANIZE BY COLUMN";
  else if (compression.equals("R") || compression.equals("B")) text << " COMPRESS YES";
  if (compression.equals("V") || compression.equals("B")) text << " VALUE COMPRESSION";
  text << ";\n";

  for (uint64_t r = 0; r < indexes->row_count();) {
    const uint64_t first = r, end = r = group_end(*indexes, r);
    create_index(text, *indexes, first, end, table.view());
  }
  if (is(*about, 0, 5, "Y")) text << "ALTER TABLE " << table.view() << " APPEND ON;\n";
  if (is(*about, 0, 6, "C")) text << "ALTER TABLE " << table.view() << " VOLATILE CARDINALITY;\n";
  for (uint64_t r = 0; r < periods->row_count(); ++r)
    if (!periods->text(r, 4).empty()) (text << "ALTER TABLE " << table.view() << " ADD VERSIONING USE HISTORY TABLE ").name(periods->text(r, 3), periods->text(r, 4)) << ";\n";
  if (!about->text(0, 7).empty()) (text << "COMMENT ON TABLE " << table.view() << " IS ").literal(about->text(0, 7)) << ";\n";
  for (uint64_t r = 0; r < columns->row_count(); ++r)
    if (!columns->text(r, kColumnRemarks).empty()) ((text << "COMMENT ON COLUMN " << table.view() << ".").name(columns->text(r, kColumnName)) << " IS ").literal(columns->text(r, kColumnRemarks)) << ";\n";
  return finish(text);
}

DbStatus Db2Connection::Catalog::define_sequence(StringView name, String* out) {
  Rows rows;
  const DbStatus status = ask_in_schema("SELECT Q.SEQTYPE, RTRIM(Q.BASE_SEQSCHEMA), Q.BASE_SEQNAME, Q.\"PRECISION\", RTRIM(D.TYPESCHEMA), D.TYPENAME, Q.REMARKS, " TCOS_COUNTER_OF("Q") " FROM SYSCAT.SEQUENCES Q "
                                        "LEFT JOIN SYSCAT.DATATYPES D ON D.TYPEID = Q.DATATYPEID AND D.METATYPE <> 'S' WHERE Q.SEQSCHEMA = ? AND Q.SEQNAME = ?", name, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  if (rows->row_count() == 0) [[unlikely]] return missing();
  Text text(out);
  if (is(*rows, 0, 0, "A")) {
    ((text << "CREATE ALIAS ").name(schema_.view(), name) << " FOR SEQUENCE ").name(rows->text(0, 1), rows->text(0, 2)) << ";\n";
    return finish(text);
  }
  (text << "CREATE SEQUENCE ").name(schema_.view(), name) << " AS ";
  const int64_t precision = number(*rows, 0, 3);
  if (!rows->is_null(0, 5)) text.name(rows->text(0, 4), rows->text(0, 5));
  else if (precision == 5 || precision == 10 || precision == 19) text << (precision == 5 ? "SMALLINT" : precision == 10 ? "INTEGER" : "BIGINT");
  else text << "DECIMAL(" << precision << ",0)";
  counter(text << " ", *rows, 0, 7);
  text << ";\n";
  if (!rows->text(0, 6).empty()) ((text << "COMMENT ON SEQUENCE ").name(schema_.view(), name) << " IS ").literal(rows->text(0, 6)) << ";\n";
  return finish(text);
}

DbStatus Db2Connection::Catalog::define_type(StringView name, String* out) {
  Rows rows, fields;
  DbStatus status = ask_in_schema(
      "SELECT T.METATYPE, T.TYPERULES, RTRIM(T.SOURCESCHEMA), T.SOURCENAME, T.LENGTH, T.SCALE, T.CODEPAGE, T.TYPESTRINGUNITS, T.STRINGUNITSLENGTH, T.ARRAY_LENGTH, RTRIM(T.ARRAYINDEXTYPESCHEMA), T.ARRAYINDEXTYPENAME, "
      "T.ARRAYINDEXTYPELENGTH, 0, 1208, T.ARRAYINDEXTYPE_STRINGUNITS, T.ARRAYINDEXTYPE_STRINGUNITSLENGTH, T.REMARKS, T.\"NULLS\", T.CONSTRAINT_TEXT FROM SYSCAT.DATATYPES T "
      "WHERE T.TYPESCHEMA = ? AND T.TYPENAME = ? AND T.TYPEMODULENAME IS NULL",
      name, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  if (rows->row_count() == 0) [[unlikely]] return missing();
  const StringView kind = rows->text(0, 0);
  Text text(out);
  (text << "CREATE TYPE ").name(schema_.view(), name) << " AS ";
  if (kind.equals("T")) {
    const bool weak = is(*rows, 0, 1, "W");
    text.type(*rows, 0, 2, true) << (weak ? " WITH WEAK TYPE RULES" : " WITH STRONG TYPE RULES");
    if (weak && is(*rows, 0, 18, "N")) text << " NOT NULL";
    if (!rows->is_null(0, 19)) text << " CHECK (" << rows->text(0, 19) << ")";
  } else if (kind.equals("A")) {
    constexpr int64_t kUnlimited = 2147483647;
    text.type(*rows, 0, 2, true) << " ARRAY[";
    if (const int64_t n = number(*rows, 0, 9); n != kUnlimited) text << n;
    text << "]";
  } else if (kind.equals("L")) {
    (text.type(*rows, 0, 2, true) << " ARRAY[").type(*rows, 0, 10, true) << "]";
  } else if (kind.equals("C")) {
    if (!rows->is_null(0, 3)) text.name(rows->text(0, 2), rows->text(0, 3)) << " ";
    text << "CURSOR";
  } else if (kind.equals("F")) {
    status = ask_in_schema("SELECT F.FIELDNAME, RTRIM(F.FIELDTYPESCHEMA), F.FIELDTYPENAME, F.LENGTH, F.SCALE, F.CODEPAGE, F.TYPESTRINGUNITS, F.STRINGUNITSLENGTH FROM SYSCAT.ROWFIELDS F "
                           "WHERE F.TYPESCHEMA = ? AND F.TYPENAME = ? AND F.TYPEMODULENAME IS NULL ORDER BY F.ORDINAL", name, &fields);
    if (status != DbStatus::Ok) [[unlikely]] return status;
    text << "ROW (\n";
    for (uint64_t r = 0; r < fields->row_count(); ++r) ((text << (r ? ",\n    " : "    ")).name(fields->text(r, 0)) << " ").type(*fields, r, 1, true);
    text << "\n)";
  } else {
    return c_.refuse(DbStatus::NotSupported, "this driver cannot put together the statement of a structured type");
  }
  text << ";\n";
  if (!rows->text(0, 17).empty()) ((text << "COMMENT ON TYPE ").name(schema_.view(), name) << " IS ").literal(rows->text(0, 17)) << ";\n";
  return finish(text);
}

// A key, unique or check constraint or a foreign key, of any table in the schema: ALTER TABLE ... ADD.
DbStatus Db2Connection::Catalog::define_constraint(StringView name, String* out) {
  Rows tables;
  DbStatus status = ask_in_schema("SELECT K.TABNAME, K.TYPE FROM SYSCAT.TABCONST K WHERE K.TABSCHEMA = ? AND K.CONSTNAME = ? AND K.TYPE IN ('P', 'U', 'K', 'F') ORDER BY K.TABNAME", name, &tables);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  if (tables->row_count() == 0) [[unlikely]] return missing();
  Text text(out);
  for (uint64_t t = 0; t < tables->row_count(); ++t) {
    const StringView table = tables->text(t, 0), type = tables->text(t, 1);
    Rows parts;
    status = type.equals("F") ? load_foreign_keys(table, &parts) : type.equals("K") ? load_checks(table, &parts) : load_keys(table, &parts);
    if (status != DbStatus::Ok) [[unlikely]] return status;
    for (uint64_t r = 0; r < parts->row_count();) {
      const uint64_t first = r, end = r = group_end(*parts, r);
      if (!parts->text(first, 0).equals(name)) continue;
      (text << "ALTER TABLE ").name(schema_.view(), table) << " ADD ";
      if (type.equals("F")) {
        foreign_key(text, *parts, first, end, true);
      } else if (type.equals("K")) {
        constraint_name(text, name);
        text << "CHECK (" << parts->text(first, 1) << ")";
        enforcement(text, *parts, first, 2, 3);
      } else {
        key_constraint(text, *parts, first, end, true);
      }
      text << ";\n";
    }
  }
  return finish(text);
}

DbStatus Db2Connection::Catalog::define_indexes(StringView name, String* out) {
  Rows rows;
  const DbStatus status = load_indexes(kNone, name, &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  if (rows->row_count() == 0) [[unlikely]] return missing();
  constexpr uint32_t kTableSchema = kIndexText + 1, kTable = kIndexText + 2;
  String table(a_);
  if (!Text(&table).name(rows->text(0, kTableSchema), rows->text(0, kTable)).ok()) [[unlikely]] return c_.no_memory();
  Text text(out);
  create_index(text, *rows, 0, rows->row_count(), table.view());
  return finish(text);
}

DbStatus Db2Connection::Catalog::define_schema(StringView name, String* out) {
  const DbParam params[] = {DbParam::from_text(name)};
  Rows rows;
  const DbStatus status = ask("SELECT RTRIM(S.SCHEMANAME), S.OWNER, S.REMARKS FROM SYSCAT.SCHEMATA S WHERE S.SCHEMANAME = ?", ArrayView<const DbParam>(params), &rows);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  if (rows->row_count() == 0) [[unlikely]] return missing();
  Text text(out);
  ((text << "CREATE SCHEMA ").name(rows->text(0, 0)) << " AUTHORIZATION ").name(rows->text(0, 1)) << ";\n";
  if (!rows->text(0, 2).empty()) ((text << "COMMENT ON SCHEMA ").name(rows->text(0, 0)) << " IS ").literal(rows->text(0, 2)) << ";\n";
  return finish(text);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

DbCatalogShape Db2Connection::catalog_shape() const {
  DbCatalogShape shape;
  shape.schemas = true;
  shape.objects = ArrayView<const DbObjectKind>(kObjects);
  shape.table_parts = ArrayView<const DbObjectKind>(kTableParts);
  return shape;
}

DbStatus Db2Connection::current_scope(String* database, String* schema) {
  database->clear();
  schema->clear();
  UniquePointer<IResultSet> row;
  const DbStatus status = execute("SELECT CURRENT SCHEMA FROM SYSIBM.SYSDUMMY1", &row);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  return row && row->row_count() && database->assign(database_.view()) && schema->assign(row->text(0, 0).trimmed()) ? DbStatus::Ok : no_memory();
}

DbStatus Db2Connection::list_objects(DbObjectKind kind, const DbScope& scope, DbObjectList* out) {
  out->clear();
  Catalog catalog(*this);
  DbStatus status = catalog.enter(scope, kind != DbObjectKind::Schema && kind != DbObjectKind::Database);
  if (status == DbStatus::Ok) status = catalog.list(kind, scope.object, out);
  if (status != DbStatus::Ok) [[unlikely]] out->clear();
  return status;
}

DbStatus Db2Connection::object_definition(DbObjectKind kind, const DbScope& scope, String* out) {
  out->clear();
  Catalog catalog(*this);
  const bool schema = kind == DbObjectKind::Schema;
  DbStatus status = catalog.enter(scope, !schema);
  if (status == DbStatus::Ok) status = catalog.define(kind, schema && scope.object.empty() ? scope.schema : scope.object, out);
  if (status != DbStatus::Ok) [[unlikely]] out->clear();
  return status;
}

bool Db2Connection::select_statement(DbObjectKind kind, const DbScope& scope, uint32_t limit, String* out) const {
  if (kind != DbObjectKind::Table && kind != DbObjectKind::View && kind != DbObjectKind::MaterializedView) return false;
  out->clear();
  Text text(out);
  text << "SELECT * FROM ";
  if (!scope.schema.empty()) text.name(scope.schema) << ".";
  text.name(scope.object) << " FETCH FIRST " << int64_t{limit} << " ROWS ONLY";
  return text.ok();
}

}  // namespace database::db2
