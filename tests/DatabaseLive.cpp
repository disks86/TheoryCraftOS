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

// A command-line client for trying the database drivers against real servers (see database_live.py, which starts the servers and checks the answers):
//   DatabaseLive URL [--ca file.pem] < script
// Each line of the script is run and what came back is printed: "= " a row (fields joined by '|', NULL as \N), "# " what a statement did, "~ " a message of the
// server, "! " a failure. A line is SQL (or what the database speaks), or
//   .params V... ;; SQL     with parameters: i:42 r:1.5 t:text b:hex y (true) n (NULL)
//   .tree [DATABASE]        everything list_objects() finds (in that one database), with definitions and rows of tables
//   .schema NAME            the same for one schema of the current database
//   .cancel MS SQL          stops the statement after MS milliseconds
//   .begin .commit .rollback .ping .scope .use NAME .hex SQL (the first field's bytes)
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <iostream>
#include <string>
#include <vector>
#include "PosixNetwork.hpp"
#include "Crypto/Crypto.hpp"
#include "Database/SystemDatabases.hpp"

using namespace database;

struct HeapAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return size ? malloc(size) : nullptr; }
  void* allocate_aligned(uint64_t size, uint64_t) override { return size ? malloc(size) : nullptr; }
  void deallocate(void* p) override { free(p); }
};

struct UrandomEntropy final : crypto::IEntropySource {
  bool read(ByteView out) override {
    FILE* f = fopen("/dev/urandom", "rb");
    if (!f) return false;
    const bool ok = fread(out.data(), 1, out.size(), f) == out.size();
    fclose(f);
    return ok;
  }
};

static HeapAllocator g_alloc;
static uint64_t wall_clock(void*) { return static_cast<uint64_t>(time(nullptr)); }
static std::string text_of(StringView v) { return std::string(v.data(), v.size()); }
static StringView view_of(const std::string& s) { return StringView(s.data(), s.size()); }

static void failed(IConnection& db, DbStatus s, const std::string& where = "") {
  const DbError& e = db.last_error();
  printf("! %s%s [%s] %s%s\n", where.c_str(), db_status_name(s), text_of(e.sqlstate.view()).c_str(), text_of(e.message.view()).c_str(), db.is_open() ? "" : " (closed)");
}

static void show(const IResultSet& r, uint64_t most = 50) {
  std::string line;
  for (uint32_t c = 0; c < r.column_count(); ++c) line += (c ? "|" : "") + text_of(r.column_name(c));
  if (r.column_count()) printf(": %s\n", line.c_str());
  for (uint64_t i = 0; i < r.row_count() && i < most; ++i) {
    line.clear();
    for (uint32_t c = 0; c < r.column_count(); ++c) line += (c ? "|" : "") + (r.is_null(i, c) ? std::string("\\N") : text_of(r.text(i, c)));
    printf("= %s\n", line.c_str());
  }
  printf("# %s rows=%llu changed=%llu\n", text_of(r.command()).c_str(), static_cast<unsigned long long>(r.row_count()), static_cast<unsigned long long>(r.rows_affected()));
}

static void show_messages(IConnection& db) {
  const std::string all = text_of(db.messages());
  size_t at = 0;
  while (at < all.size()) {
    size_t end = all.find('\n', at);
    if (end == std::string::npos) end = all.size();
    printf("~ %s\n", all.substr(at, end - at).c_str());
    at = end + 1;
  }
}

static void run(IConnection& db, const std::string& sql) {
  DbResultList results(g_alloc);
  const DbStatus s = db.execute_all(view_of(sql), &results);
  for (const UniquePointer<IResultSet>& r : results) show(*r);
  show_messages(db);
  if (s != DbStatus::Ok) failed(db, s);
}

static void run_with_params(IConnection& db, const std::string& line) {
  const size_t split = line.find(";;");
  std::vector<std::string> words, bytes;
  for (size_t at = 0; at < split;) {
    const size_t end = std::min(line.find(' ', at), split);
    if (end > at) words.push_back(line.substr(at, end - at));
    at = end + 1;
  }
  bytes.reserve(words.size());
  std::vector<DbParam> params;
  for (const std::string& w : words) {
    const std::string v = w.size() > 2 ? w.substr(2) : "";
    bytes.push_back(v);
    if (w[0] == 'i') params.push_back(DbParam::from_int(strtoll(v.c_str(), nullptr, 10)));
    else if (w[0] == 'r') params.push_back(DbParam::from_real(strtod(v.c_str(), nullptr)));
    else if (w[0] == 'y') params.push_back(DbParam::from_bool(true));
    else if (w[0] == 't') params.push_back(DbParam::from_text(view_of(bytes.back())));
    else if (w[0] == 'b') {
      std::string raw;
      for (size_t i = 0; i + 1 < v.size(); i += 2) raw.push_back(static_cast<char>(strtoul(v.substr(i, 2).c_str(), nullptr, 16)));
      bytes.back() = raw;
      params.push_back(DbParam::from_bytes(view_of(bytes.back()).bytes()));
    } else params.push_back(DbParam::null());
  }
  const std::string sql = line.substr(line.find_first_not_of(' ', split + 2));
  UniquePointer<IResultSet> r;
  const DbStatus s = db.execute(view_of(sql), ArrayView<const DbParam>(params.data(), params.size()), &r);
  if (r) show(*r);
  show_messages(db);
  if (s != DbStatus::Ok) failed(db, s);
}

static const char* kind_name(DbObjectKind k) { return db_object_kind_name(k); }

// The objects of one place; what a table has inside it, its definition and its first rows follow each table.
static void list(IConnection& db, DbObjectKind kind, const DbScope& scope, const DbCatalogShape& shape, const std::string& path) {
  DbObjectList found(g_alloc);
  const DbStatus s = db.list_objects(kind, scope, &found);
  if (s != DbStatus::Ok) return failed(db, s, path + " " + kind_name(kind) + ": ");
  for (const DbObject& o : found) {
    const std::string name = text_of(o.name.view());
    printf("- %s%s %s | %s%s%s | %s\n", path.c_str(), kind_name(kind), name.c_str(), text_of(o.detail.view()).c_str(), o.primary_key ? " PK" : "", o.nullable ? "" : " NN", text_of(o.comment.view()).c_str());
    const bool table = kind == DbObjectKind::Table || kind == DbObjectKind::View || kind == DbObjectKind::MaterializedView || kind == DbObjectKind::Collection;
    DbScope inside = scope;
    inside.object = o.name.view();
    if (table)
      for (DbObjectKind part : shape.table_parts) list(db, part, inside, shape, path + name + "/");
    if (kind == DbObjectKind::Column || kind == DbObjectKind::Key || kind == DbObjectKind::ForeignKey || kind == DbObjectKind::Index || kind == DbObjectKind::Database || kind == DbObjectKind::Schema) continue;
    String text(g_alloc);
    const DbStatus d = db.object_definition(kind, inside, &text);
    if (d == DbStatus::Ok) printf("  definition of %s: %s\n", name.c_str(), text_of(text.view()).c_str());
    else if (d != DbStatus::NotSupported) failed(db, d, "definition of " + path + name + ": ");
    text.clear();
    if (db.select_statement(kind, inside, 5, &text)) {
      UniquePointer<IResultSet> rows;
      const DbStatus q = db.execute(text.view(), &rows);
      if (q != DbStatus::Ok) failed(db, q, "rows of " + path + name + " (" + text_of(text.view()) + "): ");
      else printf("  rows of %s: %llu (%s)\n", name.c_str(), static_cast<unsigned long long>(rows->row_count()), text_of(text.view()).c_str());
    }
  }
}

static void tree_of(IConnection& db, const std::string& database, const std::string& only = "") {
  const DbCatalogShape shape = db.catalog_shape();
  DbScope scope;
  scope.database = view_of(database);
  if (!shape.schemas) {
    for (DbObjectKind kind : shape.objects) list(db, kind, scope, shape, database + "/");
    return;
  }
  DbObjectList schemas(g_alloc);
  const DbStatus s = db.list_objects(DbObjectKind::Schema, scope, &schemas);
  if (s != DbStatus::Ok) return failed(db, s, database + " schemas: ");
  for (const DbObject& o : schemas) {
    if (!only.empty() && text_of(o.name.view()) != only) continue;
    printf("- %s/Schema %s%s\n", database.c_str(), text_of(o.name.view()).c_str(), o.system ? " (system)" : "");
    scope.schema = o.name.view();
    for (DbObjectKind kind : shape.objects) list(db, kind, scope, shape, database + "/" + text_of(o.name.view()) + "/");
  }
}

static void tree(IConnection& db, const std::string& only) {
  const DbCatalogShape shape = db.catalog_shape();
  String current(g_alloc), schema(g_alloc);
  const DbStatus c = db.current_scope(&current, &schema);
  if (c != DbStatus::Ok) return failed(db, c, "scope: ");
  if (!only.empty() || !shape.databases) return tree_of(db, only.empty() ? text_of(current.view()) : only);
  DbObjectList databases(g_alloc);
  const DbStatus s = db.list_objects(DbObjectKind::Database, DbScope(), &databases);
  if (s != DbStatus::Ok) return failed(db, s, "databases: ");
  for (const DbObject& o : databases) {
    printf("- Database %s | %s%s\n", text_of(o.name.view()).c_str(), text_of(o.detail.view()).c_str(), o.system ? " (system)" : "");
    if (shape.cross_database || o.name.view().equals(current.view())) tree_of(db, text_of(o.name.view()));
  }
}

static void tree_of_schema(IConnection& db, const std::string& name) {
  String current(g_alloc), schema(g_alloc);
  const DbStatus c = db.current_scope(&current, &schema);
  if (c != DbStatus::Ok) return failed(db, c, "scope: ");
  tree_of(db, text_of(current.view()), name);
}

struct Canceller {
  IConnection* db;
  int ms;
};
static void* cancel_main(void* p) {
  Canceller* c = static_cast<Canceller*>(p);
  usleep(static_cast<useconds_t>(c->ms) * 1000);
  c->db->request_cancel();
  return nullptr;
}

int main(int argc, char** argv) {
  if (argc < 2) return fprintf(stderr, "usage: DatabaseLive URL [--ca file.pem] < script\n"), 2;
  setvbuf(stdout, nullptr, _IONBF, 0);
  network::PosixNetworkStack stack(g_alloc);
  network::SingleStackNetwork network(stack);
  UrandomEntropy entropy;
  crypto::DrbgRandom random(entropy);
  if (!random.initialize()) return 2;
  crypto::TrustStore trust(g_alloc);
  network::TlsConfig tls;
  tls.random = &random;
  tls.clock = wall_clock;
  tls.trust = &trust;
  for (int i = 2; i + 1 < argc; i += 2) {
    if (strcmp(argv[i], "--ca") != 0) continue;
    FILE* f = fopen(argv[i + 1], "rb");
    if (!f) return 2;
    std::string pem;
    char part[4096];
    for (size_t n; (n = fread(part, 1, sizeof part, f)) > 0;) pem.append(part, n);
    fclose(f);
    if (!trust.add_pem(pem.data(), pem.size())) return fprintf(stderr, "no certificate in %s\n", argv[i + 1]), 2;
  }
  SystemDatabases databases(g_alloc, network, &random, &tls);
  UniquePointer<IConnection> db;
  DbError error(g_alloc);
  const DbStatus s = databases.manager().connect(StringView(argv[1], strlen(argv[1])), &db, &error);
  if (s != DbStatus::Ok) {
    printf("! connect %s [%s] %s\n", db_status_name(s), text_of(error.sqlstate.view()).c_str(), text_of(error.message.view()).c_str());
    return 1;
  }
  printf("connected %s version=%s encrypted=%d\n", db->driver_name(), text_of(db->server_version()).c_str(), db->encrypted());
  for (std::string line; std::getline(std::cin, line);) {
    for (size_t at; (at = line.find("\\n")) != std::string::npos;) line.replace(at, 2, "\n");
    printf("> %s\n", line.substr(0, 200).c_str());
    DbStatus r = DbStatus::Ok;
    if (line == ".tree") tree(*db, "");
    else if (line.rfind(".schema ", 0) == 0) tree_of_schema(*db, line.substr(8));
    else if (line.rfind(".tree ", 0) == 0) tree(*db, line.substr(6));
    else if (line == ".begin") r = db->begin();
    else if (line == ".commit") r = db->commit();
    else if (line == ".rollback") r = db->rollback();
    else if (line == ".ping") r = db->ping();
    else if (line.rfind(".use ", 0) == 0) r = db->use_database(view_of(line).substr(5));
    else if (line.rfind(".params ", 0) == 0) run_with_params(*db, line.substr(8));
    else if (line == ".scope") {
      String database(g_alloc), schema(g_alloc);
      r = db->current_scope(&database, &schema);
      printf("= %s|%s|%d\n", text_of(database.view()).c_str(), text_of(schema.view()).c_str(), db->in_transaction());
    } else if (line.rfind(".hex ", 0) == 0) {
      UniquePointer<IResultSet> rows;
      ByteBuffer bytes(g_alloc);
      r = db->execute(view_of(line).substr(5), &rows);
      if (r == DbStatus::Ok && rows->get_bytes(0, 0, &bytes)) {
        printf("= ");
        for (uint64_t i = 0; i < bytes.size(); ++i) printf("%02x", bytes.view()[i]);
        printf("\n");
      } else if (r == DbStatus::Ok) printf("! no bytes\n");
    } else if (line.rfind(".cancel ", 0) == 0) {
      char* rest = nullptr;
      Canceller c{db.get(), static_cast<int>(strtol(line.c_str() + 8, &rest, 10))};
      pthread_t thread;
      if (pthread_create(&thread, nullptr, &cancel_main, &c) != 0) return 2;
      run(*db, rest + 1);
      pthread_join(thread, nullptr);
    } else run(*db, line);
    if (r != DbStatus::Ok) failed(*db, r);
    else if (line[0] == '.') printf("# ok\n");
  }
  db->close();
  return 0;
}
