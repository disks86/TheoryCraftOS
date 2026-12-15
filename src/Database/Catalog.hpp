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

// What a database holds, as a browser shows it: databases, schemas, tables and the rest, one level at a time. A connection says how its databases are
// laid out (DbCatalogShape) and lists the objects of one kind in one place (IConnection::list_objects).
#pragma once
#include "Database/DatabaseTypes.hpp"
#include "ObjectContainer/List.hpp"

namespace database {

enum class DbObjectKind : uint8_t {
  Database, Schema,
  Table, View, MaterializedView, Sequence, Function, Procedure, Trigger, Event, Type,   // in a schema (or a database without schemas)
  Column, Key, ForeignKey, Index,                                                       // of a table (Trigger can be too): Key is a primary key, unique or check constraint
  Collection, Entry,                                                                    // document stores: a collection; key-value stores: one key
};
constexpr uint32_t kDbObjectKindCount = 17;
// "Table" and "Tables": what one is called and what the folder with all of them is called.
const char* db_object_kind_name(DbObjectKind kind);
const char* db_object_kind_plural(DbObjectKind kind);

// One thing a database holds.
struct DbObject {
  explicit DbObject(allocators::IAllocator& allocator) : name(allocator), detail(allocator), comment(allocator) {}
  DbObject(DbObject&&) = default;
  DbObject& operator=(DbObject&&) = default;

  DbObjectKind kind = DbObjectKind::Table;
  String name;                // as the database knows it, not quoted; an overloaded function includes its argument types: "add(integer, integer)"
  String detail;              // a few words more: a column's type ("varchar(40)"), an index's columns, the table a foreign key refers to
  String comment;             // what its owner wrote about it, or ""
  bool primary_key = false;   // Column: part of the primary key
  bool nullable = true;       // Column: may be NULL
  bool system = false;        // the server's own (pg_catalog, information_schema, sys, mysql, ...)
};
using DbObjectList = List<DbObject>;

// Where an object is. What the database does not have (a schema in MySQL) stays empty. `object` is the table for what belongs to one (its columns, keys,
// indexes) and the object itself where one is meant (definition, select_statement).
struct DbScope {
  StringView database, schema, object;
};

// How the databases of a connection are laid out.
struct DbCatalogShape {
  bool databases = false;        // there are several databases, listed with DbObjectKind::Database (else everything is in the one that is connected)
  bool schemas = false;          // a database is divided in schemas
  bool cross_database = false;   // list_objects() can look into databases other than the one the connection is in (else that takes a connection to each)
  ArrayView<const DbObjectKind> objects;       // the kinds in a schema (or database), in the order to show them
  ArrayView<const DbObjectKind> table_parts;   // the kinds a Table, View, MaterializedView or Collection has inside it
};

}  // namespace database
