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

// What a PostgreSQL database holds, read from its system catalogs. The queries keep to what the catalogs have had since 9.6 (and what servers made to be compatible
// answer too); every name goes to the server as a parameter.
#include "Database/Postgres/PostgresConnection.hpp"

namespace database::postgres {

namespace {
constexpr DbObjectKind kObjects[] = {DbObjectKind::Table,    DbObjectKind::View,      DbObjectKind::MaterializedView, DbObjectKind::Function,
                                     DbObjectKind::Procedure, DbObjectKind::Sequence, DbObjectKind::Type};
constexpr DbObjectKind kTableParts[] = {DbObjectKind::Column, DbObjectKind::Key, DbObjectKind::ForeignKey, DbObjectKind::Index, DbObjectKind::Trigger};

// Every query gives: name, detail, comment, and for columns whether it is in the primary key and may be NULL; or whether the object is the server's own.
struct Listing {
  DbObjectKind kind;
  uint32_t parameters;   // 0, 1 (the schema) or 2 (the schema, the table)
  const char* sql;
};

#define TCOS_PG_RELATIONS(kinds)                                                                                                     \
  "SELECT c.relname, CASE c.relkind WHEN 'p' THEN 'partitioned' WHEN 'f' THEN 'foreign' ELSE '' END, obj_description(c.oid, 'pg_class'), " \
  "false, true FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "                                 \
  "WHERE n.nspname = ? AND c.relkind IN (" kinds ") ORDER BY 1"
#define TCOS_PG_OF_TABLE " JOIN pg_catalog.pg_namespace n ON n.oid = t.relnamespace WHERE n.nspname = ? AND t.relname = ?"

constexpr Listing kListings[] = {
    {DbObjectKind::Database, 0, "SELECT datname, '', shobj_description(oid, 'pg_database'), false, true FROM pg_catalog.pg_database WHERE datallowconn AND NOT datistemplate ORDER BY 1"},
    {DbObjectKind::Schema, 0,
     "SELECT nspname, '', obj_description(oid, 'pg_namespace'), false, true, nspname IN ('pg_catalog', 'information_schema', 'crdb_internal', 'pg_extension') "
     "FROM pg_catalog.pg_namespace WHERE nspname NOT LIKE 'pg\\_toast%' AND nspname NOT LIKE 'pg\\_temp\\_%' ORDER BY 6, 1"},
    {DbObjectKind::Table, 1, TCOS_PG_RELATIONS("'r', 'p', 'f'")},
    {DbObjectKind::View, 1, TCOS_PG_RELATIONS("'v'")},
    {DbObjectKind::MaterializedView, 1, TCOS_PG_RELATIONS("'m'")},
    {DbObjectKind::Sequence, 1, TCOS_PG_RELATIONS("'S'")},
    // (a procedure has no result type, which tells them apart on servers of every age: prokind only came with PostgreSQL 11)
    {DbObjectKind::Function, 1,
     "SELECT p.proname || '(' || pg_get_function_identity_arguments(p.oid) || ')', pg_get_function_result(p.oid), obj_description(p.oid, 'pg_proc'), false, true "
     "FROM pg_catalog.pg_proc p JOIN pg_catalog.pg_namespace n ON n.oid = p.pronamespace WHERE n.nspname = ? AND p.prorettype <> 0 ORDER BY 1"},
    {DbObjectKind::Procedure, 1,
     "SELECT p.proname || '(' || pg_get_function_identity_arguments(p.oid) || ')', '', obj_description(p.oid, 'pg_proc'), false, true "
     "FROM pg_catalog.pg_proc p JOIN pg_catalog.pg_namespace n ON n.oid = p.pronamespace WHERE n.nspname = ? AND p.prorettype = 0 ORDER BY 1"},
    {DbObjectKind::Type, 1,
     "SELECT t.typname, CASE t.typtype WHEN 'e' THEN 'enum' WHEN 'd' THEN 'domain' WHEN 'r' THEN 'range' ELSE 'composite' END, obj_description(t.oid, 'pg_type'), false, true "
     "FROM pg_catalog.pg_type t JOIN pg_catalog.pg_namespace n ON n.oid = t.typnamespace LEFT JOIN pg_catalog.pg_class c ON c.oid = t.typrelid "
     "WHERE n.nspname = ? AND (t.typtype IN ('e', 'd', 'r') OR (t.typtype = 'c' AND c.relkind = 'c')) ORDER BY 1"},
    {DbObjectKind::Column, 2,
     "SELECT a.attname, format_type(a.atttypid, a.atttypmod), col_description(t.oid, a.attnum), "
     "EXISTS (SELECT 1 FROM pg_catalog.pg_constraint k WHERE k.conrelid = t.oid AND k.contype = 'p' AND a.attnum = ANY (k.conkey)), NOT a.attnotnull "
     "FROM pg_catalog.pg_attribute a JOIN pg_catalog.pg_class t ON t.oid = a.attrelid" TCOS_PG_OF_TABLE " AND a.attnum > 0 AND NOT a.attisdropped ORDER BY a.attnum"},
    {DbObjectKind::Key, 2,
     "SELECT k.conname, pg_get_constraintdef(k.oid, true), obj_description(k.oid, 'pg_constraint'), k.contype = 'p', true "
     "FROM pg_catalog.pg_constraint k JOIN pg_catalog.pg_class t ON t.oid = k.conrelid" TCOS_PG_OF_TABLE " AND k.contype IN ('p', 'u', 'c', 'x') ORDER BY k.contype <> 'p', 1"},
    {DbObjectKind::ForeignKey, 2,
     "SELECT k.conname, pg_get_constraintdef(k.oid, true), obj_description(k.oid, 'pg_constraint'), false, true "
     "FROM pg_catalog.pg_constraint k JOIN pg_catalog.pg_class t ON t.oid = k.conrelid" TCOS_PG_OF_TABLE " AND k.contype = 'f' ORDER BY 1"},
    {DbObjectKind::Index, 2,
     "SELECT i.relname, (CASE WHEN x.indisunique THEN 'unique ' ELSE '' END) || substring(pg_get_indexdef(i.oid, 0, true) FROM ' USING (.*)$'), obj_description(i.oid, 'pg_class'), x.indisprimary, true "
     "FROM pg_catalog.pg_index x JOIN pg_catalog.pg_class t ON t.oid = x.indrelid JOIN pg_catalog.pg_class i ON i.oid = x.indexrelid" TCOS_PG_OF_TABLE " ORDER BY 1"},
    {DbObjectKind::Trigger, 2,
     "SELECT g.tgname, pg_get_triggerdef(g.oid, true), obj_description(g.oid, 'pg_trigger'), false, true "
     "FROM pg_catalog.pg_trigger g JOIN pg_catalog.pg_class t ON t.oid = g.tgrelid" TCOS_PG_OF_TABLE " AND NOT g.tgisinternal ORDER BY 1"},
};
#undef TCOS_PG_RELATIONS
#undef TCOS_PG_OF_TABLE

// "name" or "schema"."name", for what is shown to the user and for the functions that read a name ("regprocedure").
bool append_qualified(String* out, StringView schema, StringView name) {
  return append_identifier(out, SqlDialect::Postgres, schema) && out->push_back('.') && append_identifier(out, SqlDialect::Postgres, name);
}

bool put_object(const IResultSet& rows, uint64_t r, DbObjectKind kind, bool system, allocators::IAllocator& allocator, DbObjectList* out) {
  DbObject object(allocator);
  object.kind = kind;
  object.system = system;
  if (!object.name.assign(rows.text(r, 0)) || !object.detail.assign(rows.text(r, 1)) || !object.comment.assign(rows.text(r, 2))) [[unlikely]] return false;
  rows.get_bool(r, 3, &object.primary_key);
  rows.get_bool(r, 4, &object.nullable);
  if (rows.column_count() > 5) rows.get_bool(r, 5, &object.system);
  return out->push_back(util::move(object));
}
}  // namespace

DbCatalogShape PostgresConnection::catalog_shape() const {
  DbCatalogShape shape;
  shape.databases = shape.schemas = true;
  shape.objects = ArrayView<const DbObjectKind>(kObjects);
  shape.table_parts = ArrayView<const DbObjectKind>(kTableParts);
  return shape;
}

DbStatus PostgresConnection::current_scope(String* database, String* schema) {
  UniquePointer<IResultSet> rows;
  const DbStatus status = execute("SELECT current_database(), current_schema()", &rows);
  if (status != DbStatus::Ok) return status;
  const bool ok = rows && rows->row_count() && database->assign(rows->text(0, 0)) && schema->assign(rows->text(0, 1));
  if (!ok) [[unlikely]] error_.set(DbStatus::Protocol, "the server did not say which database this is");
  return ok ? DbStatus::Ok : DbStatus::Protocol;
}

DbStatus PostgresConnection::list_objects(DbObjectKind kind, const DbScope& scope, DbObjectList* out) {
  out->clear();
  const Listing* listing = nullptr;
  for (const Listing& l : kListings)
    if (l.kind == kind) listing = &l;
  if (!listing) {
    error_.set(DbStatus::NotSupported, "PostgreSQL has no objects of this kind");
    return DbStatus::NotSupported;
  }
  const DbParam params[] = {DbParam::from_text(scope.schema), DbParam::from_text(scope.object)};
  UniquePointer<IResultSet> rows;
  const DbStatus status = execute(listing->sql, ArrayView<const DbParam>(params).first(listing->parameters), &rows);
  if (status != DbStatus::Ok) return status;
  if (!rows || rows->column_count() < 5) [[unlikely]] {
    error_.set(DbStatus::Protocol, "the server's catalog gave an answer of another shape");
    return DbStatus::Protocol;
  }
  const bool system = scope.schema.equals("pg_catalog") || scope.schema.equals("information_schema");
  for (uint64_t r = 0; r < rows->row_count(); ++r)
    if (!put_object(*rows, r, kind, system, allocator_, out)) [[unlikely]] {
      error_.set(DbStatus::OutOfMemory, "out of memory");
      return DbStatus::OutOfMemory;
    }
  return DbStatus::Ok;
}

// CREATE TABLE with its columns and constraints, and then its indexes, triggers and comments: PostgreSQL keeps no text of it.
DbStatus PostgresConnection::table_definition(const DbScope& scope, String* out) {
  const DbParam params[] = {DbParam::from_text(scope.schema), DbParam::from_text(scope.object)};
  UniquePointer<IResultSet> columns, constraints, extras;
  DbStatus status = execute(
      "SELECT quote_ident(a.attname), format_type(a.atttypid, a.atttypmod), a.attnotnull, pg_get_expr(d.adbin, d.adrelid), "
      "(SELECT quote_ident(l.collname) FROM pg_catalog.pg_collation l, pg_catalog.pg_type y WHERE l.oid = a.attcollation AND y.oid = a.atttypid AND a.attcollation <> y.typcollation), "
      "to_jsonb(a) ->> 'attidentity', to_jsonb(a) ->> 'attgenerated' "   // (columns that only newer servers have: absent ones read as NULL)
      "FROM pg_catalog.pg_attribute a JOIN pg_catalog.pg_class t ON t.oid = a.attrelid JOIN pg_catalog.pg_namespace n ON n.oid = t.relnamespace "
      "LEFT JOIN pg_catalog.pg_attrdef d ON d.adrelid = a.attrelid AND d.adnum = a.attnum "
      "WHERE n.nspname = ? AND t.relname = ? AND a.attnum > 0 AND NOT a.attisdropped ORDER BY a.attnum",
      params, &columns);
  if (status != DbStatus::Ok) return status;
  if (!columns || (columns->row_count() == 0 && columns->column_count() < 7)) [[unlikely]] {
    error_.set(DbStatus::Protocol, "the server's catalog gave an answer of another shape");
    return DbStatus::Protocol;
  }
  status = execute(
      "SELECT quote_ident(k.conname), pg_get_constraintdef(k.oid) FROM pg_catalog.pg_constraint k JOIN pg_catalog.pg_class t ON t.oid = k.conrelid "
      "JOIN pg_catalog.pg_namespace n ON n.oid = t.relnamespace WHERE n.nspname = ? AND t.relname = ? AND k.contype IN ('p', 'u', 'c', 'x', 'f') "
      "ORDER BY position(k.contype::text IN 'pucxf'), k.conname",
      params, &constraints);
  if (status != DbStatus::Ok) return status;
  const DbParam four[] = {params[0], params[1], params[0], params[1], params[0], params[1], params[0], params[1]};
  status = execute(
      "SELECT 1, i.relname, pg_get_indexdef(x.indexrelid) FROM pg_catalog.pg_index x JOIN pg_catalog.pg_class t ON t.oid = x.indrelid JOIN pg_catalog.pg_class i ON i.oid = x.indexrelid "
      "JOIN pg_catalog.pg_namespace n ON n.oid = t.relnamespace WHERE n.nspname = ? AND t.relname = ? AND NOT EXISTS (SELECT 1 FROM pg_catalog.pg_constraint k WHERE k.conindid = x.indexrelid AND k.contype IN ('p', 'u', 'x')) "
      "UNION ALL SELECT 2, g.tgname, pg_get_triggerdef(g.oid) FROM pg_catalog.pg_trigger g JOIN pg_catalog.pg_class t ON t.oid = g.tgrelid JOIN pg_catalog.pg_namespace n ON n.oid = t.relnamespace "
      "WHERE n.nspname = ? AND t.relname = ? AND NOT g.tgisinternal "
      "UNION ALL SELECT 3, '', format('COMMENT ON TABLE %I.%I IS %L', n.nspname, t.relname, obj_description(t.oid, 'pg_class')) FROM pg_catalog.pg_class t JOIN pg_catalog.pg_namespace n ON n.oid = t.relnamespace "
      "WHERE n.nspname = ? AND t.relname = ? AND obj_description(t.oid, 'pg_class') IS NOT NULL "
      "UNION ALL SELECT 4, a.attname, format('COMMENT ON COLUMN %I.%I.%I IS %L', n.nspname, t.relname, a.attname, col_description(t.oid, a.attnum)) FROM pg_catalog.pg_attribute a "
      "JOIN pg_catalog.pg_class t ON t.oid = a.attrelid JOIN pg_catalog.pg_namespace n ON n.oid = t.relnamespace "
      "WHERE n.nspname = ? AND t.relname = ? AND a.attnum > 0 AND col_description(t.oid, a.attnum) IS NOT NULL ORDER BY 1, 2",
      four, &extras);
  if (status != DbStatus::Ok) return status;

  bool ok = out->append("CREATE TABLE ") && append_qualified(out, scope.schema, scope.object) && out->append(" (");
  bool first = true;
  auto item = [&] {
    ok = ok && out->append(first ? "\n  " : ",\n  ");
    first = false;
  };
  for (uint64_t r = 0; r < columns->row_count(); ++r) {
    item();
    ok = ok && out->append(columns->text(r, 0)) && out->push_back(' ') && out->append(columns->text(r, 1));
    if (!columns->text(r, 4).empty()) ok = ok && out->append(" COLLATE ") && out->append(columns->text(r, 4));
    const StringView fallback = columns->text(r, 3), identity = columns->text(r, 5), generated = columns->text(r, 6);
    if (!identity.empty()) ok = ok && out->append(identity.equals("a") ? " GENERATED ALWAYS AS IDENTITY" : " GENERATED BY DEFAULT AS IDENTITY");
    else if (!generated.empty()) ok = ok && out->append(" GENERATED ALWAYS AS (") && out->append(fallback) && out->append(generated.equals("v") ? ") VIRTUAL" : ") STORED");
    else if (!fallback.empty()) ok = ok && out->append(" DEFAULT ") && out->append(fallback);
    bool not_null = false;
    if (columns->get_bool(r, 2, &not_null) && not_null) ok = ok && out->append(" NOT NULL");
  }
  for (uint64_t r = 0; constraints && r < constraints->row_count(); ++r) {
    item();
    ok = ok && out->append("CONSTRAINT ") && out->append(constraints->text(r, 0)) && out->push_back(' ') && out->append(constraints->text(r, 1));
  }
  ok = ok && out->append("\n);\n");
  for (uint64_t r = 0; extras && r < extras->row_count(); ++r) ok = ok && out->append(extras->text(r, 2)) && out->append(";\n");
  if (!ok) [[unlikely]] {
    error_.set(DbStatus::OutOfMemory, "out of memory");
    return DbStatus::OutOfMemory;
  }
  return DbStatus::Ok;
}

DbStatus PostgresConnection::object_definition(DbObjectKind kind, const DbScope& scope, String* out) {
  out->clear();
  if (kind == DbObjectKind::Table) return table_definition(scope, out);
  // The rest is text the server has; the first column is put before it.
  const char* sql = nullptr;
  switch (kind) {
    case DbObjectKind::View:
      sql = "SELECT format(E'CREATE OR REPLACE VIEW %I.%I AS\\n', n.nspname, c.relname), pg_get_viewdef(c.oid, true) FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
            "WHERE n.nspname = ? AND c.relname = ?";
      break;
    case DbObjectKind::MaterializedView:
      sql = "SELECT format(E'CREATE MATERIALIZED VIEW %I.%I AS\\n', n.nspname, c.relname), pg_get_viewdef(c.oid, true) FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
            "WHERE n.nspname = ? AND c.relname = ?";
      break;
    case DbObjectKind::Function:
    case DbObjectKind::Procedure:
      // (the server has no text for an aggregate, so it is put together here; to_jsonb() gives NULL for what an older server does not have)
      sql = "SELECT '', CASE WHEN a.aggfnoid IS NULL THEN pg_get_functiondef(p.oid) ELSE format(E'CREATE AGGREGATE %I.%I(%s) (\\n  SFUNC = %s,\\n  STYPE = %s', n.nspname, p.proname, "
            "coalesce(nullif(pg_get_function_identity_arguments(p.oid), ''), '*'), a.aggtransfn, format_type(a.aggtranstype, NULL)) "
            "|| CASE WHEN a.aggtransspace > 0 THEN E',\\n  SSPACE = ' || a.aggtransspace ELSE '' END "
            "|| CASE WHEN a.aggfinalfn::oid <> 0 THEN E',\\n  FINALFUNC = ' || a.aggfinalfn || CASE WHEN a.aggfinalextra THEN E',\\n  FINALFUNC_EXTRA' ELSE '' END "
            "|| coalesce(E',\\n  FINALFUNC_MODIFY = ' || CASE to_jsonb(a)->>'aggfinalmodify' WHEN 'r' THEN 'READ_ONLY' WHEN 's' THEN 'SHAREABLE' WHEN 'w' THEN 'READ_WRITE' END, '') ELSE '' END "
            "|| coalesce(E',\\n  COMBINEFUNC = ' || nullif(to_jsonb(a)->>'aggcombinefn', '-'), '') || coalesce(E',\\n  SERIALFUNC = ' || nullif(to_jsonb(a)->>'aggserialfn', '-'), '') "
            "|| coalesce(E',\\n  DESERIALFUNC = ' || nullif(to_jsonb(a)->>'aggdeserialfn', '-'), '') || coalesce(E',\\n  INITCOND = ' || quote_literal(a.agginitval), '') "
            "|| CASE WHEN a.aggmtransfn::oid <> 0 THEN format(E',\\n  MSFUNC = %s,\\n  MINVFUNC = %s,\\n  MSTYPE = %s', a.aggmtransfn, a.aggminvtransfn, format_type(a.aggmtranstype, NULL)) "
            "|| CASE WHEN a.aggmtransspace > 0 THEN E',\\n  MSSPACE = ' || a.aggmtransspace ELSE '' END "
            "|| CASE WHEN a.aggmfinalfn::oid <> 0 THEN E',\\n  MFINALFUNC = ' || a.aggmfinalfn || CASE WHEN a.aggmfinalextra THEN E',\\n  MFINALFUNC_EXTRA' ELSE '' END "
            "|| coalesce(E',\\n  MFINALFUNC_MODIFY = ' || CASE to_jsonb(a)->>'aggmfinalmodify' WHEN 'r' THEN 'READ_ONLY' WHEN 's' THEN 'SHAREABLE' WHEN 'w' THEN 'READ_WRITE' END, '') ELSE '' END "
            "|| coalesce(E',\\n  MINITCOND = ' || quote_literal(a.aggminitval), '') ELSE '' END "
            "|| coalesce((SELECT format(E',\\n  SORTOP = OPERATOR(%I.%s)', m.nspname, o.oprname) FROM pg_catalog.pg_operator o JOIN pg_catalog.pg_namespace m ON m.oid = o.oprnamespace WHERE o.oid = a.aggsortop), '') "
            "|| CASE to_jsonb(p)->>'proparallel' WHEN 's' THEN E',\\n  PARALLEL = SAFE' WHEN 'r' THEN E',\\n  PARALLEL = RESTRICTED' ELSE '' END "
            "|| CASE WHEN a.aggkind = 'h' THEN E',\\n  HYPOTHETICAL' ELSE '' END || E'\\n);' END "
            "FROM pg_catalog.pg_proc p LEFT JOIN pg_catalog.pg_aggregate a ON a.aggfnoid = p.oid JOIN pg_catalog.pg_namespace n ON n.oid = p.pronamespace "
            "WHERE n.nspname = ? AND p.proname || '(' || pg_get_function_identity_arguments(p.oid) || ')' = ?";
      break;
    case DbObjectKind::Sequence:
      // (the information schema leaves out the sequences of identity columns; the view that has them came with PostgreSQL 10)
      if (major_version() >= 10) {
        sql = "SELECT '', format('CREATE SEQUENCE %I.%I AS %s START WITH %s INCREMENT BY %s MINVALUE %s MAXVALUE %s%s%s;', schemaname, sequencename, data_type, start_value, increment_by, "
              "min_value, max_value, CASE WHEN cache_size > 1 THEN ' CACHE ' || cache_size ELSE '' END, CASE WHEN cycle THEN ' CYCLE' ELSE '' END) FROM pg_catalog.pg_sequences WHERE schemaname = ? AND sequencename = ?";
        break;
      }
      sql = "SELECT '', format('CREATE SEQUENCE %I.%I AS %s START WITH %s INCREMENT BY %s MINVALUE %s MAXVALUE %s%s;', sequence_schema, sequence_name, data_type, start_value, increment, "
            "minimum_value, maximum_value, CASE cycle_option WHEN 'YES' THEN ' CYCLE' ELSE '' END) FROM information_schema.sequences WHERE sequence_schema = ? AND sequence_name = ?";
      break;
    case DbObjectKind::Type:
      sql = "SELECT format('CREATE %s %I.%I ', CASE t.typtype WHEN 'd' THEN 'DOMAIN' ELSE 'TYPE' END, n.nspname, t.typname), CASE t.typtype "
            "WHEN 'e' THEN 'AS ENUM (' || (SELECT string_agg(quote_literal(e.enumlabel), ', ' ORDER BY e.enumsortorder) FROM pg_catalog.pg_enum e WHERE e.enumtypid = t.oid) || ');' "
            "WHEN 'd' THEN 'AS ' || format_type(t.typbasetype, t.typtypmod) || coalesce(' DEFAULT ' || t.typdefault, '') || CASE WHEN t.typnotnull THEN ' NOT NULL' ELSE '' END || "
            "coalesce((SELECT string_agg(' CONSTRAINT ' || quote_ident(k.conname) || ' ' || pg_get_constraintdef(k.oid), '' ORDER BY k.conname) FROM pg_catalog.pg_constraint k WHERE k.contypid = t.oid AND k.contype = 'c'), '') || ';' "
            "WHEN 'r' THEN 'AS RANGE (SUBTYPE = ' || (SELECT format_type(g.rngsubtype, NULL) FROM pg_catalog.pg_range g WHERE g.rngtypid = t.oid) || ');' "
            "ELSE 'AS (' || coalesce((SELECT string_agg(quote_ident(a.attname) || ' ' || format_type(a.atttypid, a.atttypmod), ', ' ORDER BY a.attnum) FROM pg_catalog.pg_attribute a "
            "WHERE a.attrelid = t.typrelid AND a.attnum > 0 AND NOT a.attisdropped), '') || ');' END "
            "FROM pg_catalog.pg_type t JOIN pg_catalog.pg_namespace n ON n.oid = t.typnamespace WHERE n.nspname = ? AND t.typname = ?";
      break;
    default:
      error_.set(DbStatus::NotSupported, "PostgreSQL has no definition for this kind of object");
      return DbStatus::NotSupported;
  }
  const DbParam params[] = {DbParam::from_text(scope.schema), DbParam::from_text(scope.object)};
  UniquePointer<IResultSet> rows;
  const DbStatus status = execute(sql, params, &rows);
  if (status != DbStatus::Ok) return status;
  if (!rows || rows->row_count() == 0) {
    error_.set(DbStatus::Server, "the object is no longer there");
    return DbStatus::Server;
  }
  if (!out->append(rows->text(0, 0)) || !out->append(rows->text(0, 1)) || !out->push_back('\n')) [[unlikely]] {
    error_.set(DbStatus::OutOfMemory, "out of memory");
    return DbStatus::OutOfMemory;
  }
  return DbStatus::Ok;
}

}  // namespace database::postgres
