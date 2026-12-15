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

// CREATE, DROP and ALTER; REINDEX and ANALYZE.
#pragma once
#include "Database/Sqlite/Change.hpp"

namespace database::sqlite {

class Definer {
 public:
  Definer(Engine& engine, Arena& arena, Program& program) : engine_(engine), allocator_(engine.allocator()), arena_(arena), program_(program), fault_(engine.fault()), changer_(engine, arena, program) {}
  [[nodiscard]] bool run(Statement* s);

 private:
  // One row of sqlite_schema.
  struct Entry {
    StringView type, name, table, sql;
    int64_t root = 0;
    int64_t rowid = 0;
    bool has_sql = true;
    bool changed = false, removed = false;
  };

  bool create_table(Statement* s);
  bool create_index(Statement* s);
  bool create_view(Statement* s);
  bool create_trigger(Statement* s);
  bool drop_table(Statement* s);
  bool drop_index(Statement* s);
  bool drop_trigger(Statement* s);
  bool reindex(Statement* s);
  bool analyze(Statement* s);

  // --- ALTER TABLE (Alter.cpp)
  bool rename_table(Statement* s);
  bool add_column(Statement* s);
  bool rename_column(Statement* s);
  bool drop_column(Statement* s);
  bool find_alterable(Statement* s, Table** out);
  // Finds the places in the SQL of an object where the watched name stands. `column`: its name ("" for the table itself).
  bool find_names(const Entry& entry, uint32_t database, NameWatch& watch, StringView column, Vec<StringView>* out);
  bool rename_everywhere(Table* table, int32_t column, const Name& new_name, bool quote);
  bool replace_names(StringView sql, const Vec<StringView>& places, const Name& new_name, bool quote, StringView* out);
  // Reads the schema again and looks at all views and triggers. `when`: "", " after rename", ...
  bool test_schema(uint32_t database, const char* when, bool strict = false);
  // Puts 'texts' that are written in "double quotes" in single ones, so that no name can be taken for one.
  bool fix_quotes(uint32_t database);
  // The place in CREATE TABLE behind the last column: the comma in front of the constraints, or the ')'.
  bool end_of_columns(const Table& table, const Statement& create, uint64_t* out);

  // --- Names
  // The database a new object goes to.
  bool target_database(Statement* s, uint32_t* out);
  bool check_name(StringView name);
  bool database_of(const Name& schema, uint32_t* out);
  // Looks in the temporary database, the main one and the others, or only in `schema`. find(database) says whether it is there.
  template <class Find>
  bool find_object(const Name& schema, uint32_t* database, Find&& find) {
    if (!schema.empty()) {
      const int32_t db = engine_.find_database(schema.text);
      if (db < 0 || !engine_.has_database(static_cast<uint32_t>(db))) return false;
      *database = static_cast<uint32_t>(db);
      return find(*database);
    }
    for (uint32_t i = 0; i < engine_.database_count(); ++i) {
      const uint32_t db = i < 2 ? 1 - i : i;
      if (!engine_.has_database(db) || !find(db)) continue;
      *database = db;
      return true;
    }
    return false;
  }

  // --- sqlite_schema
  bool add_entry(uint32_t database, const char* type, StringView name, StringView table, uint32_t root, StringView sql);
  bool read_entries(uint32_t database, Vec<Entry>* out);
  bool write_entries(uint32_t database, const Vec<Entry>& entries);
  bool drop_roots(uint32_t database, Vec<uint32_t> roots);
  bool delete_where(uint32_t database, StringView table, uint32_t column, StringView value, bool case_matters);
  bool make_text(StringView* out, const char* before, StringView text);

  Engine& engine_;
  allocators::IAllocator& allocator_;
  Arena& arena_;
  Program& program_;
  Fault& fault_;
  Changer changer_;
};

// PRAGMA integrity_check.
class Checker {
 public:
  Checker(Engine& engine, uint32_t database, uint32_t most) : engine_(engine), allocator_(engine.allocator()), fault_(engine.fault()), db_(engine.database(database)), most_(most), pages_(allocator_), messages_(allocator_) {}
  // `only`: just this table. `quick`: indexes are not compared with their tables.
  [[nodiscard]] bool run(Changer& changer, const Table* only, bool quick);
  List<String>& messages() { return messages_; }

 private:
  template <class... Parts>
  bool say(const Parts&... parts) {   // false: that is enough
    Fault text(allocator_);
    (void)text.set(Code::Error, parts...);
    String s(allocator_);
    if (!s.assign(text.message()) || !messages_.push_back(util::move(s))) [[unlikely]] return false;
    return messages_.count() < most_;
  }
  bool full() const { return messages_.count() >= most_; }
  bool use_page(uint32_t page, uint32_t root, const char* what);
  void check_map(uint32_t page, uint8_t type, uint32_t parent, uint32_t root);
  bool check_tree(uint32_t root, uint32_t page, bool table, uint32_t depth, int64_t* low, int64_t* high, uint32_t* leaf_depth);
  bool check_free_list();
  bool check_rows(Changer& changer, const Table& table, bool quick);

  Engine& engine_;
  allocators::IAllocator& allocator_;
  Fault& fault_;
  AttachedDatabase& db_;
  uint32_t most_;
  bool vacuum_ = false;
  PageSet pages_;
  List<String> messages_;
};

}  // namespace database::sqlite
