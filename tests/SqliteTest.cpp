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

// Host-side tests for the SQLite driver: statements and their answers, parameters, types, limits, transactions, the catalog, several connections to one file, what is
// left when the machine stops or the disk fails at any moment (SqliteCrash.cpp), files that are cut off or have wrong bits, and running out of memory at every point.
// Started with --run it carries out commands from its standard input for scripts/sqlite_differential.py, which compares the engine with the real SQLite.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "Database/DatabaseManager.hpp"
#include "Database/Sqlite/Engine.hpp"
#include "Database/Sqlite/SqliteDriver.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"

using namespace database;
using sqlite::SqliteDriver;

int run_sqlite_script();   // SqliteRunner.cpp
struct SqliteCrashes {     // SqliteCrash.cpp
  std::vector<std::string> problems, files;
  long states = 0, failures = 0;
};
void run_sqlite_crashes(const std::string& setup, const std::vector<std::string>& units, unsigned seeds, const char* folder, SqliteCrashes* out);

static int g_failed = 0;
static void check(bool ok, int line, const char* what) {
  if (ok) return;
  printf("FAILED line %d: %s\n", line, what);
  ++g_failed;
}
#define CHECK(...) check(static_cast<bool>(__VA_ARGS__), __LINE__, #__VA_ARGS__)

struct TestAllocator final : allocators::IAllocator {
  long live = 0, budget = -1;   // budget: fails after so many allocations
  void* allocate(uint64_t size) override { return allocate_aligned(size, 16); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (__atomic_load_n(&budget, __ATOMIC_RELAXED) == 0) return nullptr;
    if (budget > 0) --budget;
    __atomic_fetch_add(&live, 1, __ATOMIC_RELAXED);
    return alignment <= 16 ? malloc(size) : aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment);
  }
  void deallocate(void* p) override {
    if (p) __atomic_fetch_sub(&live, 1, __ATOMIC_RELAXED);
    free(p);
  }
};

static std::string str(StringView v) { return std::string(v.data() ? v.data() : "", v.size()); }
static StringView view(const std::string& s) { return StringView(s.data(), s.size()); }

// A result as text: the columns, then the rows: "a,b|1,2|3,NULL".
static std::string show(const IResultSet& r) {
  std::string s;
  for (uint32_t c = 0; c < r.column_count(); ++c) s += (c ? "," : "") + str(r.column_name(c));
  for (uint64_t i = 0; i < r.row_count(); ++i) {
    s += "|";
    for (uint32_t c = 0; c < r.column_count(); ++c) s += (c ? "," : "") + (r.is_null(i, c) ? std::string("NULL") : str(r.text(i, c)));
  }
  return s;
}
static void same(const std::string& got, const std::string& wanted, int line) {
  if (got == wanted) return;
  printf("FAILED line %d:\n  got    %s\n  wanted %s\n", line, got.c_str(), wanted.c_str());
  ++g_failed;
}
#define SAME(got, wanted) same(got, wanted, __LINE__)

struct NoTransport final : IDatabaseTransport {
  DbStatus open(const Endpoint&, const TlsProbe*, UniquePointer<stream::IStream>*, bool*, DbError*) override { return DbStatus::NotSupported; }
};

// A driver with files in memory, and what the tests ask of it.
struct Place {
  TestAllocator allocator;
  UniquePointer<filesystem::RamFileSystem> files = UniquePointer<filesystem::RamFileSystem>::make(allocator, allocator);
  UniquePointer<SqliteDriver> driver = UniquePointer<SqliteDriver>::make(allocator, allocator);
  NoTransport transport;
  DbError error{allocator};
  Place() { driver->set_file_system(files.get()); }
  ~Place() { CHECK(driver && files); }

  UniquePointer<IConnection> open(const char* path = "/t.db", uint64_t limit = 0) {
    ConnectionOptions options(allocator);
    CHECK(options.database.assign(path));
    if (limit) options.max_result_bytes = limit;
    UniquePointer<IConnection> c;
    (void)driver->connect(options, transport, &c, &error);
    return c;
  }
  UniquePointer<IConnection> fresh(const char* path = "/t.db") {
    CHECK(driver->create_database(path, &error) == DbStatus::Ok);
    return open(path);
  }
};

static std::string ask(IConnection& db, const std::string& sql, std::initializer_list<DbParam> params = {}) {
  UniquePointer<IResultSet> r;
  if (db.execute(view(sql), ArrayView<const DbParam>(params.begin(), params.size()), &r) != DbStatus::Ok) return "!" + str(db.last_error().message.view());
  return r ? show(*r) : "nothing";
}
#define ASK(db, sql, wanted) same(ask(*db, sql), wanted, __LINE__)

static void test_driver() {
  Place p;
  CHECK(str(StringView(p.driver->name())) == "sqlite" && str(StringView(p.driver->display_name())) == "SQLite");
  CHECK(p.driver->handles_scheme("sqlite") && p.driver->handles_scheme("sqlite3") && !p.driver->handles_scheme("mysql"));
  CHECK(!p.driver->needs_transport());
  const DbLoginFields f = p.driver->login_fields();
  CHECK(f.file && !f.host && !f.database && !f.login && !f.tls);

  CHECK(!p.open("/no.db"));
  CHECK(p.error.status == DbStatus::ConnectFailed);
  SAME(str(p.error.message.view()), "there is no file /no.db");
  CHECK(!p.open(""));
  CHECK(p.error.status == DbStatus::InvalidArgument);
  CHECK(p.files->create_directory("/folder") == filesystem::Status::Ok);
  CHECK(!p.open("/folder"));
  CHECK(p.driver->create_database("/none/x.db", &p.error) != DbStatus::Ok);
  CHECK(p.driver->create_database("/t.db", &p.error) == DbStatus::Ok);
  CHECK(p.driver->create_database("/t.db", &p.error) == DbStatus::InvalidArgument);
  filesystem::DirectoryEntry entry;
  CHECK(p.files->stat("/t.db", &entry) == filesystem::Status::Ok && entry.size == 4096);

  UniquePointer<IConnection> db = p.open();
  CHECK(db && db->is_open() && !db->encrypted() && db->can_cancel() && db->dialect() == SqlDialect::Sqlite);
  CHECK(str(StringView(db->driver_name())) == "sqlite" && db->ping() == DbStatus::Ok);
  ASK(db, "create table t(a)", "");
  db->close();
  db->close();
  CHECK(!db->is_open() && db->ping() == DbStatus::Closed && db->execute("select 1") == DbStatus::Closed);

  // A file that is something else.
  UniquePointer<filesystem::IFile> file;
  uint64_t n;
  CHECK(p.files->open_file("/text.txt", filesystem::OpenMode::CreateTruncate, &file) == filesystem::Status::Ok);
  const std::string text(5000, 'x');
  CHECK(file->write(0, view(text).bytes(), &n) == filesystem::Status::Ok);
  file.reset();
  db = p.open("/text.txt");
  if (db) SAME(ask(*db, "select * from sqlite_schema"), "!file is not a database");
  else SAME(str(p.error.message.view()), "file is not a database");

  // Through the manager, by URL.
  DatabaseManager manager(p.allocator);
  CHECK(manager.add_driver(p.driver.get()));
  UniquePointer<IConnection> by_url;
  CHECK(manager.connect("sqlite:///t.db", &by_url, &p.error) == DbStatus::Ok);
  if (by_url) ASK(by_url, "select name from sqlite_schema", "name|t");
  db = p.open(":memory:");
  CHECK(db);
  ASK(db, "create table x(y); insert into x values(1); select * from x", "y|1");
}

static void test_statements() {
  Place p;
  UniquePointer<IConnection> db = p.fresh();
  if (!db) return CHECK(db);
  ASK(db, "create table t(id integer primary key, name text not null unique, price real, data blob)", "");
  UniquePointer<IResultSet> r;
  CHECK(db->execute("insert into t(name, price, data) values('a', 1, x'00ff'), ('b', 2.5, null)", &r) == DbStatus::Ok);
  CHECK(r->rows_affected() == 2);
  SAME(str(r->command()), "INSERT 2");
  CHECK(db->execute("select * from t order by id", &r) == DbStatus::Ok);
  SAME(show(*r), "id,name,price,data|1,a,1.0,\\x00ff|2,b,2.5,NULL");
  CHECK(r->column_type(0) == DbType::Integer && r->column_type(1) == DbType::Text && r->column_type(2) == DbType::Real && r->column_type(3) == DbType::Bytes);
  ByteBuffer bytes(p.allocator);
  CHECK(r->get_bytes(0, 3, &bytes) && bytes.size() == 2 && bytes.view()[0] == 0 && bytes.view()[1] == 0xFF);
  SAME(str(r->command()), "SELECT 2");

  ASK(db, "select 1e100, 0.1, 1e15, 1e16, -0.0, 9223372036854775807, 100.0, 1.0/3", "1e100,0.1,1e15,1e16,-0.0,9223372036854775807,100.0,1.0/3|1.0e+100,0.1,1.0e+15,1.0e+16,0.0,9223372036854775807,100.0,0.333333333333333");
  // (SQLite's own words)
  ASK(db, "select * from x", "!no such table: x");
  ASK(db, "insert into t(name) values('a')", "!UNIQUE constraint failed: t.name");
  SAME(str(db->last_error().sqlstate.view()), "SQLITE_CONSTRAINT_UNIQUE");
  CHECK(db->last_error().status == DbStatus::Server);
  ASK(db, "insert into t(id) values(9)", "!NOT NULL constraint failed: t.name");
  ASK(db, "select nope from t", "!no such column: nope");
  ASK(db, "selec 1", "!near \"selec\": syntax error");
  ASK(db, "select 'a", "!unrecognized token: \"'a\"");
  ASK(db, "", "");
  ASK(db, "-- nothing\n", "");
  ASK(db, "explain select 1", "!EXPLAIN is not supported");

  // Parameters.
  SAME(ask(*db, "select ?, ?, ?, ?, ?, ?", {DbParam::null(), DbParam::from_bool(true), DbParam::from_int(-5), DbParam::from_real(1.5), DbParam::from_text("it's"), DbParam::from_bytes(StringView("\x01").bytes())}),
       "?,?,?,?,?,?|NULL,1,-5,1.5,it's,\\x01");
  SAME(ask(*db, "select ?2, ?1, :x, @y, :x", {DbParam::from_int(1), DbParam::from_int(2), DbParam::from_int(3), DbParam::from_int(4)}), "?2,?1,:x,@y,:x|2,1,3,4,3");
  SAME(ask(*db, "select name from t where id = ? and '?' = '?' -- ?", {DbParam::from_int(2)}), "name|b");
  CHECK(ask(*db, "select ?, ?", {DbParam::from_int(1)})[0] == '!');
  CHECK(db->last_error().status == DbStatus::InvalidArgument);
  CHECK(ask(*db, "select ?", {DbParam::from_int(1), DbParam::from_int(1)})[0] == '!');
  CHECK(db->last_error().status == DbStatus::InvalidArgument);

  // Several statements.
  DbResultList all(p.allocator);
  CHECK(db->execute_all("select 1 a; insert into t(name) values('c'); select name from t where id = 3; select * from nowhere; select 2", &all) == DbStatus::Server);
  CHECK(all.count() == 3);
  if (all.count() == 3) SAME(show(*all[0]) + " " + str(all[1]->command()) + " " + show(*all[2]), "a|1 INSERT 1 name|c");

  // Bytes and text in one column: text that looks like bytes is written as bytes.
  ASK(db, "select column1 from (values(x'41'), ('\\x42'), ('plain'))", "column1|\\x41|\\x5c783432|plain");

  // Transactions.
  CHECK(!db->in_transaction() && db->begin() == DbStatus::Ok && db->in_transaction());
  ASK(db, "delete from t", "");
  CHECK(db->rollback() == DbStatus::Ok && !db->in_transaction());
  ASK(db, "select count(*) from t", "count(*)|3");
  CHECK(db->begin() == DbStatus::Ok);
  ASK(db, "update t set price = 7; savepoint s; delete from t; rollback to s", "");
  CHECK(db->commit() == DbStatus::Ok);
  ASK(db, "select sum(price) from t", "sum(price)|21.0");
  CHECK(db->commit() == DbStatus::Server);

  // A limit on the answer.
  UniquePointer<IConnection> small = p.open("/t.db", 100000);
  CHECK(small->execute("with recursive n(i) as (select 1 union all select i + 1 from n) select i from n", &r) == DbStatus::TooLarge);
  CHECK(small->is_open());
  ASK(small, "select count(*) from t", "count(*)|3");

  // Expressions that go on for too long are refused, not followed until the stack is full.
  std::string deep;
  for (int i = 0; i < 100000; ++i) deep += "(";
  CHECK(ask(*db, "select " + deep)[0] == '!');
  deep.clear();
  for (int i = 0; i < 100000; ++i) deep += "1+";
  CHECK(ask(*db, "select " + deep + "1")[0] == '!');
  deep.clear();
  for (int i = 0; i < 100000; ++i) deep += "-";
  CHECK(ask(*db, "select - " + deep + "1").size() > 0);
  deep.clear();
  for (int i = 0; i < 5000; ++i) deep += "select * from (";
  CHECK(ask(*db, deep)[0] == '!');
  ASK(db, "create table r(a); create trigger g after insert on r begin insert into r values(new.a + 1); end; pragma recursive_triggers = on", "");
  ASK(db, "insert into r values(1)", "!too many levels of trigger recursion");
  ASK(db, "select count(*) from r", "count(*)|0");
  ASK(db, "create view v1 as select * from v2; create view v2 as select * from v1", "");
  ASK(db, "select * from v1", "!view v1 is circularly defined");
}

static void test_cancel() {
  Place p;
  UniquePointer<IConnection> db = p.fresh();
  if (!db) return CHECK(db);
  bool done = false;
  std::thread other([&] {
    while (!__atomic_load_n(&done, __ATOMIC_ACQUIRE)) {
      usleep(20000);
      db->request_cancel();
    }
  });
  const DbStatus s = db->execute("with recursive n(i) as (select 1 union all select i + 1 from n) select count(*) from n");
  __atomic_store_n(&done, true, __ATOMIC_RELEASE);
  other.join();
  CHECK(s == DbStatus::Cancelled);
  ASK(db, "select 1", "1|1");
}

static std::string list(IConnection& db, DbObjectKind kind, const char* object = "") {
  DbObjectList out(const_cast<allocators::IAllocator&>(db.last_error().message.allocator()));
  DbScope scope;
  scope.object = object;
  if (db.list_objects(kind, scope, &out) != DbStatus::Ok) return "!" + str(db.last_error().message.view());
  std::string s;
  for (const DbObject& o : out) s += str(o.name.view()) + "[" + str(o.detail.view()) + (o.primary_key ? "*" : "") + (o.nullable ? "" : "!") + (o.system ? "~" : "") + "] ";
  return s;
}

static void test_catalog() {
  Place p;
  UniquePointer<IConnection> db = p.fresh();
  if (!db) return CHECK(db);
  ASK(db,
      "create table person(id integer primary key autoincrement, name varchar(40) not null, born date default '2000-01-01', check(length(name) > 1), unique(name, born));"
      "create table pet(name text, owner int references person(id) on delete cascade, kind, primary key(name, owner)) without rowid;"
      "create index by_kind on pet(kind desc, lower(name)) where kind is not null; create view owners as select p.name, count(*) pets from person p join pet on owner = p.id group by p.id;"
      "create trigger watch after insert on pet begin select 1; end", "");
  const DbCatalogShape shape = db->catalog_shape();
  CHECK(!shape.databases && !shape.schemas && shape.objects.size() == 3 && shape.table_parts.size() == 5);
  SAME(list(*db, DbObjectKind::Table), "person[] pet[] sqlite_schema[~] sqlite_sequence[~] ");
  SAME(list(*db, DbObjectKind::View), "owners[] ");
  SAME(list(*db, DbObjectKind::Trigger), "watch[AFTER INSERT ON pet] ");
  SAME(list(*db, DbObjectKind::Trigger, "pet"), "watch[AFTER INSERT] ");
  SAME(list(*db, DbObjectKind::Trigger, "person"), "");
  SAME(list(*db, DbObjectKind::Column, "person"), "id[INTEGER*!] name[varchar(40)!] born[date] ");
  SAME(list(*db, DbObjectKind::Column, "pet"), "name[TEXT*!] owner[INT*!] kind[] ");
  SAME(list(*db, DbObjectKind::Column, "owners"), "name[varchar(40)] pets[] ");
  SAME(list(*db, DbObjectKind::Key, "person"), "PRIMARY KEY[(id) AUTOINCREMENT] sqlite_autoindex_person_1[UNIQUE (name, born)] CHECK 1[CHECK (length(name) > 1)] ");
  SAME(list(*db, DbObjectKind::Key, "pet"), "PRIMARY KEY[(name, owner)] ");
  SAME(list(*db, DbObjectKind::ForeignKey, "pet"), "owner[-> person (id) ON DELETE CASCADE] ");
  SAME(list(*db, DbObjectKind::Index, "pet"), "sqlite_autoindex_pet_1[UNIQUE (name, owner)~] by_kind[(kind DESC, <expression>) WHERE kind is not null] ");
  CHECK(list(*db, DbObjectKind::Column, "nothing")[0] == '!');
  CHECK(list(*db, DbObjectKind::Procedure)[0] == '!' && db->last_error().status == DbStatus::NotSupported);
  String sql(p.allocator);
  DbScope scope;
  scope.object = "by_kind";
  CHECK(db->object_definition(DbObjectKind::Index, scope, &sql) == DbStatus::Ok);
  SAME(str(sql.view()), "CREATE INDEX by_kind on pet(kind desc, lower(name)) where kind is not null");
  scope.object = "owners";
  CHECK(db->object_definition(DbObjectKind::View, scope, &sql) == DbStatus::Ok && sql.view().starts_with("CREATE VIEW owners as"));
  CHECK(db->select_statement(DbObjectKind::View, scope, 10, &sql));
  SAME(str(sql.view()), "SELECT * FROM \"owners\" LIMIT 10");
  CHECK(ask(*db, str(sql.view()))[0] != '!');
  scope.object = "watch";
  CHECK(db->object_definition(DbObjectKind::Trigger, scope, &sql) == DbStatus::Ok);
  scope.object = "none";
  CHECK(db->object_definition(DbObjectKind::Table, scope, &sql) == DbStatus::Server);

  // A virtual table of a module this engine does not have: it is listed, and asking for its rows says why there are none.
  ASK(db, "pragma writable_schema = on; insert into sqlite_schema values('table', 'words', 'words', 0, 'CREATE VIRTUAL TABLE words USING fts5(a, b)'); pragma writable_schema = off", "");
  db->close();
  db = p.open();
  CHECK(list(*db, DbObjectKind::Table).find("words[virtual table, fts5]") != std::string::npos);
  SAME(ask(*db, "select * from words"), "!no such module: fts5");
}

// The files in memory for several threads: here all threads look like one to the recursive mutex of RamFileSystem, so that it keeps none of them out.
template <class Work>
static auto alone(std::mutex& mutex, Work&& work) {
  std::lock_guard<std::mutex> hold(mutex);
  return work();
}
struct LockedFiles final : filesystem::IFileSystem {
  explicit LockedFiles(filesystem::RamFileSystem& files) : files(files) {}
  filesystem::RamFileSystem& files;
  mutable std::mutex mutex;
  struct File final : filesystem::IFile {
    File(UniquePointer<filesystem::IFile>&& file, std::mutex& mutex) : file(util::move(file)), mutex(mutex) {}
    ~File() {
      std::lock_guard<std::mutex> hold(mutex);
      file.reset();
    }
    UniquePointer<filesystem::IFile> file;
    std::mutex& mutex;
    uint64_t size() const override { return alone(mutex, [&] { return file->size(); }); }
    filesystem::Status read(uint64_t offset, ByteView to, uint64_t* n) override { return alone(mutex, [&] { return file->read(offset, to, n); }); }
    filesystem::Status write(uint64_t offset, ConstByteView from, uint64_t* n) override { return alone(mutex, [&] { return file->write(offset, from, n); }); }
    filesystem::Status resize(uint64_t n) override { return alone(mutex, [&] { return file->resize(n); }); }
    filesystem::Status flush() override { return filesystem::Status::Ok; }
  };
  filesystem::FileSystemInfo info() const override { return files.info(); }
  filesystem::Status open_file(StringView path, filesystem::OpenMode mode, UniquePointer<filesystem::IFile>* out) override {
    std::lock_guard<std::mutex> hold(mutex);
    UniquePointer<filesystem::IFile> file;
    const filesystem::Status s = files.open_file(path, mode, &file);
    if (s == filesystem::Status::Ok) *out = UniquePointer<File>::make(memory, util::move(file), mutex);
    return s;
  }
  filesystem::Status open_directory(StringView path, UniquePointer<filesystem::IDirectory>* d) override { return alone(mutex, [&] { return files.open_directory(path, d); }); }
  filesystem::Status stat(StringView path, filesystem::DirectoryEntry* e) override { return alone(mutex, [&] { return files.stat(path, e); }); }
  filesystem::Status create_directory(StringView path) override { return alone(mutex, [&] { return files.create_directory(path); }); }
  filesystem::Status remove(StringView path) override { return alone(mutex, [&] { return files.remove(path); }); }
  filesystem::Status rename(StringView from, StringView to) override { return alone(mutex, [&] { return files.rename(from, to); }); }
  filesystem::Status flush() override { return filesystem::Status::Ok; }
  TestAllocator memory;
};

static void test_sharing() {
  for (const char* mode : {"delete", "wal"}) {
    Place p;
    UniquePointer<IConnection> a = p.fresh(), b = p.open(), c = p.open("//./t.db");
    if (!a || !b || !c) return CHECK(a && b && c);
    for (IConnection* x : {a.get(), b.get(), c.get()}) CHECK(ask(*x, "pragma busy_timeout = 0")[0] != '!');
    CHECK(ask(*a, std::string("pragma journal_mode = ") + mode) == std::string("journal_mode|") + mode);
    const bool wal = !strcmp(mode, "wal");
    ASK(a, "create table t(x)", "");
    ASK(b, "insert into t values(1)", "");
    ASK(c, "select * from t", "x|1");
    ASK(a, "begin; insert into t values(2)", "");
    ASK(b, "select * from t", "x|1");
    ASK(b, "insert into t values(3)", "!database is locked");
    SAME(str(b->last_error().sqlstate.view()), "SQLITE_BUSY");
    ASK(c, "begin; select * from t", "x|1");
    ASK(a, "commit", wal ? "" : "!database is locked");
    ASK(c, "select * from t", "x|1");
    ASK(c, "commit", "");
    if (!wal) ASK(a, "commit", "");
    ASK(c, "select * from t", "x|1|2");
    ASK(b, "alter table t rename to u", "");
    ASK(a, "select * from t", "!no such table: t");
    ASK(a, "select * from u", "x|1|2");
    // A connection that goes away in the middle of a transaction leaves nothing behind.
    ASK(b, "begin; delete from u", "");
    b.reset();
    ASK(a, "select count(*) from u", "count(*)|2");
    ASK(a, "insert into u values(9)", "");
    ASK(c, "pragma integrity_check", "integrity_check|ok");
  }
  // Threads that all add to one table: none of it is lost.
  Place p;
  LockedFiles locked(*p.files);
  p.driver->set_file_system(&locked);
  UniquePointer<IConnection> db = p.fresh();
  ASK(db, "create table t(who, n, primary key(who, n)); pragma journal_mode = wal", "journal_mode|wal");
  std::vector<std::thread> threads;
  std::vector<int> added(4);
  for (int w = 0; w < 4; ++w)
    threads.emplace_back([&, w] {
      ConnectionOptions options(p.allocator);
      (void)options.database.assign("/t.db");
      UniquePointer<IConnection> mine;
      DbError error(p.allocator);
      NoTransport none;
      if (p.driver->connect(options, none, &mine, &error) != DbStatus::Ok || mine->execute("pragma busy_timeout = 0") != DbStatus::Ok) return;
      for (int i = 0; i < 200; ++i) {
        const DbParam values[] = {DbParam::from_int(w), DbParam::from_int(i)};
        for (int tries = 0; tries < 100000; ++tries) {
          if (mine->execute("insert into t values(?, ?)", values, nullptr) == DbStatus::Ok) {
            ++added[static_cast<size_t>(w)];
            break;
          }
          usleep(50);
        }
        if (i % 10 == 0) (void)mine->execute("select count(*) from t");
      }
    });
  for (std::thread& t : threads) t.join();
  CHECK(added[0] == 200 && added[1] == 200 && added[2] == 200 && added[3] == 200);
  ASK(db, "select count(*) from t", "count(*)|800");
  ASK(db, "pragma integrity_check", "integrity_check|ok");
}

static void test_files() {
  Place p;
  // A vacuum into another file, and attaching it.
  UniquePointer<IConnection> db = p.fresh();
  ASK(db, "create table t(a integer primary key, b); with recursive n(i) as (select 1 union all select i + 1 from n limit 500) insert into t select i, hex(zeroblob(i)) from n; delete from t where a % 2", "");
  ASK(db, "vacuum into '/copy.db'", "");
  ASK(db, "attach '/copy.db' as c", "");
  ASK(db, "select count(*), sum(length(b)) from c.t", "count(*),sum(length(b))|250,125500");
  ASK(db, "select count(*) from (select * from t except select * from c.t)", "count(*)|0");
  ASK(db, "vacuum into '/copy.db'", "!output file already exists");
  ASK(db, "begin; delete from t; delete from c.t where a > 10; rollback", "");
  ASK(db, "select count(*) from t, c.t", "count(*)|62500");
  ASK(db, "detach c; pragma integrity_check", "integrity_check|ok");
  ASK(db, "attach '/nothere/x.db' as y", "!unable to open database: /nothere/x.db");
}

// --- Damaged files

static std::string read_file(filesystem::RamFileSystem& files, const char* path) {
  UniquePointer<filesystem::IFile> f;
  std::string s;
  if (files.open_file(path, filesystem::OpenMode::Read, &f) != filesystem::Status::Ok) return s;
  s.resize(f->size());
  uint64_t n;
  (void)f->read(0, ByteView(reinterpret_cast<uint8_t*>(s.data()), s.size()), &n);
  return s;
}
static void write_file(filesystem::RamFileSystem& files, const char* path, const std::string& s) {
  UniquePointer<filesystem::IFile> f;
  uint64_t n;
  CHECK(files.open_file(path, filesystem::OpenMode::CreateTruncate, &f) == filesystem::Status::Ok && f->write(0, view(s).bytes(), &n) == filesystem::Status::Ok);
}

struct Ignore final : sqlite::AnswerSink {
  uint64_t rows = 0;
  std::string first;   // value of the last answer
  bool columns(ArrayView<const sqlite::AnswerColumn>) override { return first.clear(), true; }
  sqlite::Flow row(ArrayView<const sqlite::Value> v) override {
    if (first.empty() && v.size()) first = v[0].has_bytes() ? str(v[0].text()) : std::to_string(v[0].integer());
    return ++rows < 20000 ? sqlite::Flow::Go : sqlite::Flow::Stop;
  }
};

// Everything the engine does with a file, on one that can have anything in it. It has to come to an end and may not touch memory that is not its own.
static void use_damaged(TestAllocator& allocator, const std::string& db, const std::string& log, const std::string& journal) {
  filesystem::RamFileSystem files(allocator);
  write_file(files, "/t.db", db);
  if (!log.empty()) write_file(files, "/t.db-wal", log);
  if (!journal.empty()) write_file(files, "/t.db-journal", journal);
  sqlite::FileRegistry registry(allocator);
  sqlite::Engine engine(allocator, registry, &files);
  if (!engine.open("/t.db", false)) return;
  for (const char* sql : {"select * from sqlite_schema", "pragma integrity_check", "select * from t", "select b from t where b > 'k' order by b", "select * from w where a = 'k5'", "select * from w order by a desc",
                          "select count(*) from t a join t b on a.b = b.b", "pragma foreign_key_check", "insert into t(b, c) values('new', zeroblob(3000))", "insert into w values('new', 1)", "update t set c = 'x' where a % 5 = 0",
                          "delete from t where a % 3 = 1", "delete from w where a > 'k5'", "create index extra on t(c)", "drop table if exists w", "pragma incremental_vacuum", "analyze", "reindex", "vacuum", "select count(*) from t"}) {
    const StringView text(sql);
    uint64_t at = 0;
    uint32_t variables = 0;
    bool done;
    Ignore sink;
    (void)engine.run_next(text, &at, &variables, ArrayView<const sqlite::Value>(), sink, &done);
  }
}

static void test_damage(uint32_t seed) {
  TestAllocator allocator;
  struct Case {
    std::string db, log, journal;
  };
  std::vector<Case> cases;
  for (const char* start : {"pragma page_size = 512", "pragma page_size = 512; pragma auto_vacuum = 2; pragma encoding = 'UTF-16le'", "pragma page_size = 1024; pragma journal_mode = wal", "pragma page_size = 4096; pragma auto_vacuum = 1"}) {
    Place p;
    UniquePointer<IConnection> db = p.open(":memory:");
    db.reset();
    {
      sqlite::FileRegistry registry(p.allocator);
      sqlite::Engine engine(p.allocator, registry, p.files.get());
      CHECK(engine.open("/t.db", true));
      const std::string all = std::string(start) +
                              "; create table t(a integer primary key, b text unique, c); create table w(a text primary key, b) without rowid; create index i on t(c, b desc) where a > 3;"
                              "with recursive n(i) as (select 1 union all select i + 1 from n limit 60) insert into t select i, 'k' || i, zeroblob(i * 37 % 900) from n;"
                              "insert into w select b, c from t; delete from t where a between 10 and 20; pragma cache_size = 10; begin; update t set b = b || 'y'; insert into w values('z', 5)";
      uint64_t at = 0;
      uint32_t variables = 0;
      for (bool done = false; !done;) {
        Ignore sink;
        if (!engine.run_next(view(all), &at, &variables, ArrayView<const sqlite::Value>(), sink, &done)) {
          CHECK(!"the file could not be made");
          printf("  %s\n", str(engine.fault().message()).c_str());
          break;
        }
      }
      // (as it is in the middle of a transaction: with a journal, or with frames in the log that do not count yet)
      cases.push_back({read_file(*p.files, "/t.db"), read_file(*p.files, "/t.db-wal"), read_file(*p.files, "/t.db-journal")});
    }
    cases.push_back({read_file(*p.files, "/t.db"), "", ""});
  }
  uint32_t x = seed;
  const auto next = [&] { return x = x * 1664525 + 1013904223, x >> 8; };
  unsigned used = 0;
  for (const Case& c : cases) {
    CHECK(c.db.size() > 400);
    for (unsigned i = 0; i < 40; ++i, ++used) {   // cut off
      const size_t n = next() % c.db.size();
      use_damaged(allocator, c.db.substr(0, i % 2 ? n : n / 512 * 512), c.log, "");
      if (!c.log.empty()) use_damaged(allocator, c.db, c.log.substr(0, next() % c.log.size()), "");
      if (!c.journal.empty()) use_damaged(allocator, c.db, "", c.journal.substr(0, next() % c.journal.size()));
    }
    for (unsigned i = 0; i < 400; ++i, ++used) {   // wrong bits: in the header of the file, in those of the pages, anywhere
      Case d = c;
      const unsigned count = 1 + next() % 4;
      for (unsigned k = 0; k < count; ++k) {
        std::string& in = !d.log.empty() && i % 4 == 1 ? d.log : !d.journal.empty() && i % 4 == 2 ? d.journal : d.db;
        const size_t at = i % 8 == 0 ? next() % 100 : i % 2 ? (next() % (in.size() / 512)) * 512 + next() % 40 : next() % in.size();
        in[at % in.size()] = i % 3 ? static_cast<char>(in[at % in.size()] ^ (1 << next() % 8)) : static_cast<char>(next());
      }
      use_damaged(allocator, d.db, d.log, i % 4 == 2 ? d.journal : "");
    }
  }
  CHECK(allocator.live == 0);
  printf("%u damaged files\n", used);
}

static void test_memory() {
  // Running out of memory at every point: an error, and the database is as before.
  TestAllocator fine, allocator;
  long runs = 0;
  for (const char* sql : {"insert into t select a + 100, b || 'x', c from t", "select b, count(*), group_concat(c) over (order by b) from t group by b order by 2", "create index i on t(c, a); drop table w", "alter table t rename column c to d",
                          "with recursive n(i) as (select 1 union all select i + 1 from n limit 9) select json_group_array(i), (select max(b) from t where a < i) from n", "update t set b = (select max(a) from w) where a in (select a from w)",
                          "vacuum", "pragma integrity_check", "delete from t where a > 2"}) {
    const int before = g_failed;
    for (long budget = 0;; budget += budget < 300 ? 1 : 7) {
      filesystem::RamFileSystem files(fine);   // (the files have all the memory they want)
      sqlite::FileRegistry registry(allocator);
      UniquePointer<sqlite::Engine> engine = UniquePointer<sqlite::Engine>::make(fine, allocator, registry, &files);
      Ignore sink;
      const auto run = [&](const char* text) {
        uint64_t at = 0;
        uint32_t variables = 0;
        for (bool done = false; !done;)
          if (!engine->run_next(StringView(text), &at, &variables, ArrayView<const sqlite::Value>(), sink, &done)) return false;
        return true;
      };
      allocator.budget = -1;
      CHECK(engine->open("/t.db", true) && run("create table t(a integer primary key, b text unique, c); create table w(a primary key, b) without rowid; insert into t values(1, 'one', 1.5), (2, 'two', null), (3, zeroblob(5000), 3); "
                                               "insert into w select b, a from t"));
      allocator.budget = budget;
      const bool ok = run(sql);
      allocator.budget = -1;
      ++runs;
      if (!ok && sqlite::primary_code(engine->fault().code_or_memory()) != sqlite::Code::NoMem) {
        printf("FAILED: without memory: %s\n", str(engine->fault().message()).c_str());
        ++g_failed;
      }
      sink.rows = 0;
      CHECK(run("pragma integrity_check") && sink.first == "ok");
      if (!ok) CHECK(run("select count(*) || '|' || count(b) || '|' || count(c) || '|' || (select count(*) from w) from t") && sink.first == "3|3|2|3");
      CHECK(run("insert into t(a, b) values(1000, 'after')"));
      if (g_failed > before) printf("  (%s, budget %ld)\n", sql, budget);
      engine.reset();
      if (ok || g_failed > before) break;
    }
  }
  CHECK(allocator.live == 0 && fine.live == 0);
  printf("%ld runs with little memory\n", runs);
}

static void test_crashes() {
  const std::string rows = "with recursive n(i) as (select 1 union all select i+1 from n limit 30) insert into t select i, 'k'||i, printf('%.*c', i*40, 'x') from n";
  const std::vector<std::string> units = {"insert into t values(100,'new','n')", "update t set c = c || 'yy' where a % 3 = 0", "begin; delete from t where a < 20; create table u(x); insert into u values(1),(2); commit", "drop table u", "vacuum"};
  long states = 0, failures = 0;
  const auto run = [&](const std::string& setup, const std::vector<std::string>& work) {
    SqliteCrashes r;
    run_sqlite_crashes(setup, work, 3, nullptr, &r);
    states += r.states;
    failures += r.failures;
    for (const std::string& s : r.problems) printf("FAILED crash: %s\n", s.c_str());
    g_failed += static_cast<int>(r.problems.size());
  };
  const std::string table = "; create table t(a integer primary key, b text unique, c); " + rows;
  run("pragma page_size = 1024" + table, units);
  run("pragma page_size = 512; pragma journal_mode = wal; pragma wal_autocheckpoint = 20" + table, units);
  run("pragma page_size = 512; pragma auto_vacuum = 1; pragma journal_mode = persist; pragma cache_size = 10" + table, units);
  run("pragma page_size = 512; pragma journal_mode = truncate" + table, {units[0], "pragma journal_mode = wal", units[1], "pragma wal_checkpoint(truncate)", "pragma journal_mode = delete", units[2]});
  run("attach '/u.db' as other; create table t(a integer primary key, b); create table other.u(a integer primary key, b)",
      {"begin; insert into t values(1,'x'); insert into u values(1,'y'); commit", "begin; update t set b='xx'; update u set b='yy'; commit"});
  printf("%ld states after a crash, %ld failures of the disk\n", states, failures);
}

int main(int argc, char** argv) {
  if (argc > 1 && !strcmp(argv[1], "--run")) return run_sqlite_script();
  alarm(900);   // (a file that keeps the engine busy forever is a failure too)
  if (argc > 2 && !strcmp(argv[1], "--damage")) return test_damage(static_cast<uint32_t>(atoi(argv[2]))), g_failed != 0;   // (other damage each time)
  test_driver();
  test_statements();
  test_cancel();
  test_catalog();
  test_sharing();
  test_files();
  test_damage(12345);
  test_memory();
  test_crashes();
  if (g_failed) printf("%d checks failed\n", g_failed);
  else printf("SqliteTest: all tests passed\n");
  return g_failed ? 1 : 0;
}
