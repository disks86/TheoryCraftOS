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

// Host-side tests of the Oracle driver against a pretend server (tests/FakeOracle.hpp): the listener with its refusals and redirects, the login with both kinds of verifier, the
// bytes of every type of column, NUMBER at its edges, large objects, parameters, PL/SQL with its output and errors, transactions, cursors as results, cancelling and
// running out of time, limits, the catalog; then answers cut short at every byte, split at every byte and with every bit flipped.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <string>
#include <vector>
#include "Crypto/Random.hpp"
#include "Database/DatabaseManager.hpp"
#include "Database/Oracle/OracleConnection.hpp"
#include "Database/Oracle/OracleDriver.hpp"
#include "Database/Oracle/OracleJson.hpp"
#include "Database/Oracle/OracleText.hpp"
#include "Database/Oracle/OracleValues.hpp"
#include "Stream/StreamBase.hpp"
#include "FakeOracle.hpp"

using namespace database;
using namespace database::oracle;
using ora::Bytes;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  int fail_after = -1;   // allocations that still work
  void* allocate(uint64_t size) override {
    if (fail_after == 0) return nullptr;
    if (fail_after > 0) --fail_after;
    ++live;
    return malloc(size);
  }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static std::string str(StringView v) { return std::string(v.data() ? v.data() : "", v.size()); }
static ConstByteView view(const Bytes& b) { return ConstByteView(reinterpret_cast<const uint8_t*>(b.data()), b.size()); }

struct TestRandom final : crypto::IRandom {
  uint32_t state = 12345;
  bool works = true;
  bool fill(ByteView out) override {
    for (uint8_t& b : out) state = state * 1103515245 + 12345, b = uint8_t(state >> 16);
    return works;
  }
};

struct FakeStream final : stream::StreamBase {
  explicit FakeStream(FakeOracle* s, size_t most) : server(s), piece(most) {}
  bool can_read() const override { return !closed_; }
  bool can_write() const override { return !closed_; }
  bool can_timeout() const override { return true; }
  stream::StreamStatus read(ByteView buffer, uint64_t* count) override {
    *count = 0;
    if (closed_) return stream::StreamStatus::Closed;
    if (position >= server->out.size()) {
      if (server->dropped) return stream::StreamStatus::Ok;   // the end of the connection
      if (server->on_wait) server->on_wait();
      if (position >= server->out.size()) return stream::StreamStatus::TimedOut;
    }
    const size_t n = std::min({size_t(buffer.size()), server->out.size() - position, piece});
    memcpy(buffer.data(), server->out.data() + position, n);
    position += n;
    *count = n;
    return stream::StreamStatus::Ok;
  }
  stream::StreamStatus write(ConstByteView data) override {
    if (closed_) return stream::StreamStatus::Closed;
    server->feed(data.data(), data.size());
    return stream::StreamStatus::Ok;
  }
  stream::StreamStatus set_read_timeout(uint32_t) override { return stream::StreamStatus::Ok; }
  stream::StreamStatus set_write_timeout(uint32_t) override { return stream::StreamStatus::Ok; }
  FakeOracle* server;
  size_t position = 0, piece;
};

struct FakeTransport final : IDatabaseTransport {
  explicit FakeTransport(allocators::IAllocator& a) : allocator(&a) {}
  allocators::IAllocator* allocator;
  std::map<std::string, FakeOracle*> servers;   // by "host:port"
  std::vector<std::string> opened;
  int tls_starts = 0, tls_restarts = 0;
  DbStatus restart_status = DbStatus::Ok;
  TlsFraming framing = TlsFraming::TdsPrelogin;
  DbStatus tls_status = DbStatus::Ok;
  size_t piece = ~size_t{0};
  DbStatus open(const Endpoint& e, const TlsProbe* probe, UniquePointer<stream::IStream>* out, bool* encrypted, DbError* error) override {
    const std::string where = str(e.host) + ":" + std::to_string(e.port);
    opened.push_back(where);
    CHECK(!probe);
    *encrypted = false;
    const auto found = servers.find(where);
    if (found == servers.end()) {
      error->set(DbStatus::ConnectFailed, "nobody there");
      return DbStatus::ConnectFailed;
    }
    found->second->fresh();
    *out = UniquePointer<stream::IStream>(UniquePointer<FakeStream>::make(*allocator, found->second, piece));
    if (!*out) {
      error->set(DbStatus::OutOfMemory, "out of memory");
      return DbStatus::OutOfMemory;
    }
    return DbStatus::Ok;
  }
  bool can_encrypt() const override { return true; }
  DbStatus start_tls(const Endpoint&, TlsFraming f, UniquePointer<stream::IStream>*, DbError* error) override {
    ++tls_starts;
    framing = f;
    if (tls_status != DbStatus::Ok) error->set(tls_status, "the handshake failed");
    return tls_status;   // (the pretend server does not mind that it stays in the clear)
  }
  DbStatus restart_tls(const Endpoint&, UniquePointer<stream::IStream>*, DbError* error) override {
    ++tls_restarts;
    if (restart_status != DbStatus::Ok) error->set(restart_status, "the second handshake failed");
    return restart_status;
  }
};

static ConnectionOptions options(TestAllocator& a, const char* user = "scott", const char* database = "shop.test") {
  ConnectionOptions o(a);
  o.driver.assign("oracle");
  o.host.assign("db.test");
  o.user.assign(user);
  o.password.assign("tiger");
  o.database.assign(database);
  return o;
}

// A connection to a pretend server, with everything that takes.
struct Bench {
  TestAllocator a;
  FakeOracle server;
  TestRandom random;
  FakeTransport transport{a};
  OracleDriver driver{a, &random};
  UniquePointer<IConnection> db;
  DbError error{a};
  UniquePointer<IResultSet> rows;
  bool may_complain = false;
  Bench() { transport.servers["db.test:1521"] = &server; }
  ~Bench() {
    if (may_complain) return;
    for (const std::string& c : server.complaints) printf("FAILED: the server complains: %s\n", c.c_str()), ++g_failed;
  }
  DbStatus connect(const ConnectionOptions& o) { return driver.connect(o, transport, &db, &error); }
  DbStatus connect() { return connect(options(a)); }
  DbStatus run(const char* sql) { return db->execute(sql, &rows); }
  DbStatus run(const char* sql, std::vector<DbParam> params) { return db->execute(sql, ArrayView<const DbParam>(params.data(), params.size()), &rows); }
  std::string cell(uint64_t r, uint32_t c) { return rows ? str(rows->text(r, c)) : "(no rows)"; }
  std::string message() { return str(db->last_error().message.view()); }
  std::string detail() { return str(db->last_error().detail.view()); }
  // One statement, one answer: rows of one or more columns that all come at once.
  void give(const std::vector<ora::Column>& columns, const std::vector<Bytes>& list) {
    server.answer = [this, columns, list](const ora::Call&) {
      Bytes b = ora::describe(columns, server.fv) + ora::row_header();
      for (const Bytes& r : list) b += ora::row(r);
      return b + server.end(1403, "ORA-01403: no data found\n", list.size(), 7);
    };
  }
};

// ------------------------------------------------------------------------------------------------------------------------------------------------------

static void test_text() {
  TestAllocator a;
  {
    const auto translated = [&](const char* sql, const char* expected, uint32_t markers) {
      String out(a);
      uint32_t count = 99;
      const bool ok = translate_markers(sql, &out, &count) && str(out.view()) == expected && count == markers;
      if (!ok) printf("   \"%s\" became \"%s\" with %u markers\n", sql, out.c_str(), count);
      return ok;
    };
    CHECK(translated("SELECT * FROM t WHERE a = ? AND b=?", "SELECT * FROM t WHERE a = :1 AND b=:2", 2));
    CHECK(translated("SELECT 'is it?', \"hm?\", ?", "SELECT 'is it?', \"hm?\", :1", 1) && translated("SELECT 'it''s ?', ?", "SELECT 'it''s ?', :1", 1));
    CHECK(translated("q'[it's ?]' || ?", "q'[it's ?]' || :1", 1) && translated("Nq'!don't?!',?", "Nq'!don't?!',:1", 1) && translated("q'(a')?)',?", "q'(a')?)',:1", 1) && translated("Q'{?}',q'<?>'", "Q'{?}',q'<?>'", 0));
    CHECK(translated("1 -- why?\n, ?", "1 -- why?\n, :1", 1) && translated("/* a ? */ ?", "/* a ? */ :1", 1) && translated("a ?? b, ?", "a ? b, :1", 1) && translated("z=?1", "z=:1 1", 1));
    CHECK(translated("", "", 0) && translated("?", ":1", 1) && translated("'open ?", "'open ?", 0) && translated("/* open ?", "/* open ?", 0) && translated("q'[open ?", "q'[open ?", 0) && translated("q'", "q'", 0));

    const StatementInfo select = examine(" /* x */ (SELECT 1 FROM dual)"), insert = examine("insert into t values (?, ?) returning id, b into ?, ?"), block = examine("<<a>> begin null; end;");
    CHECK(select.kind == StatementKind::Query && insert.kind == StatementKind::Change && insert.returning && insert.first_returned == 2 && block.kind == StatementKind::Block);
    CHECK(examine("with x as (select 1 from dual) select * from x").kind == StatementKind::Query && examine("declare x int; begin null; end;").kind == StatementKind::Block && examine("call p(?)").kind == StatementKind::Block);
    CHECK(examine("commit").transaction == TransactionWord::Ends && examine("rollback to savepoint a").transaction == TransactionWord::None && examine("ROLLBACK WORK").transaction == TransactionWord::Ends);
    CHECK(examine("set transaction read only").transaction == TransactionWord::Starts && examine("alter session set x = 1").kind == StatementKind::Other && examine("drop table t").kind == StatementKind::Definition);
    const StatementInfo made = examine("create or replace editionable package body \"My\".pack as"), compiled = examine("alter type s.t compile");
    CHECK(str(made.compiled.type) == "PACKAGE BODY" && str(made.compiled.schema) == "\"My\"" && str(made.compiled.name) == "pack" && !made.compiled.with_body);
    CHECK(str(compiled.compiled.type) == "TYPE" && compiled.compiled.with_body && examine("alter table t add x int").compiled.type.empty() && examine("create table t (a int)").compiled.type.empty());

    const auto named = [&](const char* sql, const char* expected) {
      String s(a);
      return append_statement_name(&s, sql) && str(s.view()) == expected;
    };
    CHECK(named("create table x (a int)", "CREATE TABLE") && named("create or replace procedure p", "CREATE OR REPLACE PROCEDURE") && named("truncate table t", "TRUNCATE TABLE") && named("Commit", "COMMIT") && named("", ""));
    String name(a);
    CHECK(append_catalog_name(&name, "emp$1") && append_catalog_name(&name, "\"Emp\"") && str(name.view()) == "EMP$1Emp");
    CHECK(str(sqlstate_of(1)) == "23000" && str(sqlstate_of(942)) == "42S02" && sqlstate_of(20001).empty());
    uint64_t at = 12;   // in "SELECT :1 + x": the x
    String out(a);
    uint32_t count = 0;
    CHECK(translate_markers("SELECT ? + x", &out, &count, &at) && at == 11);
  }
  CHECK(a.live == 0);
}

template <class F>
static std::string made(TestAllocator& a, F&& f) {
  String s(a);
  const Decoded d = f(&s);
  return d == Decoded::Ok ? str(s.view()) : d == Decoded::Malformed ? "(malformed)" : "(no memory)";
}

static void test_values() {
  TestAllocator a;
  {
    const auto number = [&](const char* hex) { return made(a, [&](String* s) { return append_number(s, view(ora::hex(hex))); }); };
    // As DUMP() shows them.
    CHECK(number("80") == "0" && number("C1 02") == "1" && number("C2 02") == "100" && number("C2 02 18") == "123" && number("3D 64 4E 66") == "-123" && number("C0 33") == "0.5" && number("3F 33 66") == "-0.5");
    CHECK(number("C3 0D 23 39 4F 5B") == "123456.789" && number("C0 02") == "0.01" && number("BF 0B") == "0.001" && number("C1 0B") == "10" && number("3D 64 66") == "-100" && number("C1 04 0F 10") == "3.1415");
    CHECK(number("FF 65") == "Infinity" && number("00") == "-Infinity" && number("FF 64") == "9.9E+125" && number("80 02") == "1E-130" && number("C1 00") == "(malformed)" && number("") == "(malformed)" && number("C1") == "(malformed)");
    CHECK(number("D4 64 64 64 64 64 64 64 64 64 64 64 64 64 64 64 64 64 64 64") == std::string(38, '9') + "00");
    CHECK(number("C1 66") == "(malformed)" && number("C1 02 02 02 02 02 02 02 02 02 02 02 02 02 02 02 02 02 02 02 02 02 02") == "(malformed)");
    for (const int64_t v : {int64_t(0), int64_t(1), int64_t(-1), int64_t(99), int64_t(100), int64_t(-100), int64_t(1234567890123), int64_t(-9999), INT64_MAX, INT64_MIN, int64_t(1000000), int64_t(10)}) {
      ByteBuffer b(a);
      CHECK(append_oracle_number(&b, v) && b.size() <= kMaxNumber);
      const Bytes raw(reinterpret_cast<const char*>(b.view().data()), b.size());
      CHECK(FakeOracle::number_of(raw) == v && made(a, [&](String* s) { return append_number(s, b.view()); }) == std::to_string(v));
    }
    const auto real = [&](const char* hex) { return made(a, [&](String* s) { return append_binary_float(s, view(ora::hex(hex))); }); };
    CHECK(real("BF800000") == "1" && real("407FFFFF") == "-1" && real("BFF8000000000000") == "1.5" && real("4007FFFFFFFFFFFF") == "-1.5" && real("8000000000000000") == "0" && real("FFC00000") == "NaN");
    CHECK(real("FF800000") == "Infinity" && real("007FFFFF") == "-Infinity" && real("BF8000") == "(malformed)");
    for (const double v : {0.0, 1.0, -1.0, 1.5e300, -2.25e-300, 3.141592653589793}) {
      ByteBuffer b(a);
      uint64_t bits = 0;
      CHECK(append_oracle_double(&b, v) && b.size() == 8 && read_binary_float(b.view(), &bits) && __builtin_bit_cast(double, bits) == v);
    }
    const auto date = [&](const char* hex, bool fraction, int digits, bool local) { return made(a, [&](String* s) { return append_date(s, view(ora::hex(hex)), fraction, digits, local); }); };
    CHECK(date("787C021D183C3C", false, 0, false) == "2024-02-29 23:59:59" && date("2E5301010101 01", false, 0, false) == "-5417-01-01 00:00:00" && date("787C021D183C", false, 0, false) == "(malformed)");
    CHECK(date("787C021D183C3C 075BCD15", true, 6, false) == "2024-02-29 23:59:59.123456" && date("787C021D183C3C", true, 3, false) == "2024-02-29 23:59:59.000" && date("787C021D183C3C 1DCD6500", true, kAsNeeded, false) == "2024-02-29 23:59:59.5");
    CHECK(date("787C021D173C3C 00000000 163C", true, 0, false) == "2024-03-01 00:59:59 +02:00" && date("787C021D183C3C 00000000 0F1E", true, 0, false) == "2024-02-29 18:29:59 -05:30");
    CHECK(date("787C021D183C3C 00000000", true, 0, true) == "2024-02-29 23:59:59 +00:00");
    CHECK(date("787C021D183C3C 00000000 C23C", true, 0, false) == "2024-02-29 23:59:59 +00:00");   // (a named region)
    CHECK(date("787C0D1D183C3C", false, 0, false) == "(malformed)");
    const auto days = [&](const char* hex) { return made(a, [&](String* s) { return append_interval_days(s, view(ora::hex(hex)), kAsNeeded); }); };
    const auto years = [&](const char* hex) { return made(a, [&](String* s) { return append_interval_years(s, view(ora::hex(hex))); }); };
    CHECK(days("80000005 46505A 9DCD6500") == "5 10:20:30.5" && days("7FFFFFFF 3C3C3C 80000000") == "-1 00:00:00" && days("80000000 3C3C3B 80000000") == "-0 00:00:01" && days("8000") == "(malformed)");
    CHECK(years("80000002 3F") == "2-03" && years("80000000 3B") == "-0-01" && years("7FFFFFFF 3A") == "-1-02" && years("") == "(malformed)");
    Rowid r;
    r.object = 73196, r.file = 4, r.block = 151, r.slot = 0;
    CHECK(made(a, [&](String* s) { return decoded(append_rowid(s, r)); }) == "AAAR3sAAEAAAACXAAA");

    const auto vector = [&](const char* hex) { return made(a, [&](String* s) { return append_vector(s, view(ora::hex(hex))); }); };
    CHECK(vector("DB 00 0012 02 00000003 0000000000000000 BF800000 C0200000 3FBFFFFF") == "[1,2.5,-3]");
    CHECK(vector("DB 00 0000 04 00000003 01 FF 80") == "[1,-1,-128]" && vector("DB 01 0000 05 00000010 AB 01") == "[171,1]" && vector("DB 02 0020 04 0000000A 0002 00000001 00000007 05 FB") == "[10,[1,7],[5,-5]]");
    CHECK(vector("DB 00 0000 03 00000001 BFF8000000000000") == "[1.5]" && vector("DB 00 0000 04 00000003 01") == "(malformed)" && vector("DA") == "(malformed)" && vector("DB 00 0000 04 FFFFFFFF") == "(malformed)");
  }
  CHECK(a.live == 0);
}

// An OSON image, put together the way Oracle's documentation of the binary format lays it out: {"a":1,"b":[true,null,"hi"],"c":{...}}.
static Bytes oson() {
  const Bytes names = ora::u8(1) + "a" + ora::u8(1) + "b" + ora::u8(2) + "c\"";
  // The tree: an object of three fields, one byte for its count, two for each offset.
  Bytes tree = ora::u8(0x84) + ora::u8(3) + ora::u8(1) + ora::u8(2) + ora::u8(3);
  const size_t offsets = tree.size();
  tree += Bytes(6, '\0');
  const auto here = [&](size_t i, size_t base) { tree[base + i * 2] = char(tree.size() >> 8), tree[base + i * 2 + 1] = char(tree.size()); };
  here(0, offsets), tree += ora::u8(0x21) + ora::hex("C102");                      // 1
  here(1, offsets);
  tree += ora::u8(0xC0) + ora::u8(3);
  const size_t inner = tree.size();
  tree += Bytes(6, '\0');
  here(0, inner), tree += ora::u8(0x31);
  here(1, inner), tree += ora::u8(0x30);
  here(2, inner), tree += ora::u8(3) + "h\"\n";
  here(2, offsets), tree += ora::u8(0x3C) + ora::hex("787C021D183C3C");
  return ora::hex("FF4A5A 01 2106") + ora::u8(3) + ora::be16(uint32_t(names.size())) + ora::be16(uint32_t(tree.size())) + ora::be16(0) + ora::hex("0A 0B 0C") + ora::be16(0) + ora::be16(2) + ora::be16(4) + names + tree;
}
static const char* const kOsonText = "{\"a\":1,\"b\":[true,null,\"h\\\"\\n\"],\"c\\\"\":\"2024-02-29T23:59:59\"}";

static void test_json() {
  TestAllocator a;
  {
    const auto json = [&](const Bytes& image, uint64_t limit, bool* large) { return made(a, [&](String* s) { return append_oson(a, s, view(image), limit, large); }); };
    bool large = false;
    const Bytes image = oson();
    CHECK(json(image, 1000, &large) == kOsonText && !large);
    CHECK(json(image, 10, &large).empty() && large);
    CHECK(json(ora::hex("FF4A5A 01 0010 0003 02 6869"), 100, &large) == "\"hi\"");
    for (size_t n = 0; n < image.size(); ++n) CHECK(json(image.substr(0, n), 1000, &large) == "(malformed)");
    for (size_t i = 0; i < image.size() * 8; ++i) {
      Bytes bad = image;
      bad[i / 8] = char(bad[i / 8] ^ (1 << (i % 8)));
      (void)json(bad, 100000, &large);
    }
    Bytes loop = ora::hex("FF4A5A 01 0000 00 0000 0004 0000 C001 0000");   // an array that is in itself
    CHECK(json(loop, 1 << 20, &large) == "(malformed)");
  }
  CHECK(a.live == 0);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

static void test_login() {
  for (const int verifier : {12, 11}) {
    for (const bool fast : {true, false}) {
      for (const int fv : {7, 8, 9, 13, 24}) {
        for (const size_t piece : {~size_t{0}, size_t{1}}) {
          Bench b;
          b.server.verifier = verifier, b.server.fast = fast, b.server.fv = fv, b.server.old_flag = fv == 8, b.server.marks_end = fv == 24, b.server.version = fv == 24 ? 319 : fv == 7 ? 315 : 318;
          b.server.end_message = piece == 1;
          if (fv == 7) b.server.fast = false;
          b.server.user = "scott";
          b.server.release = fv >= 11 ? 0x13030000 : 0x0C200100;
          b.transport.piece = piece;
          const DbStatus s = b.connect();
          CHECK(s == DbStatus::Ok);
          if (s != DbStatus::Ok) {
            printf("   verifier %d, fast %d, version %d: %s\n", verifier, fast, fv, b.error.message.c_str());
            continue;
          }
          CHECK(b.server.login_user == "scott" && b.server.login_mode == 0x101 && b.server.login["AUTH_PROGRAM_NM"] == "TheoryCraftOS" && b.db->is_open() && !b.db->encrypted());
          CHECK(str(b.db->server_version()) == (fv >= 11 ? "19.3.0.0.0" : "12.2.0.1.0"));
          CHECK(b.server.connect_string == "(DESCRIPTION=(ADDRESS=(PROTOCOL=tcp)(HOST=db.test)(PORT=1521))(CONNECT_DATA=(SERVICE_NAME=shop.test)(CID=(PROGRAM=TheoryCraftOS)(HOST=TheoryCraftOS)(USER=user))))");
          CHECK(b.db->ping() == DbStatus::Ok && b.server.did("PING") && b.db->messages().empty() && b.db->last_error().status == DbStatus::Ok);
          b.db->close();
          b.db->close();
          CHECK(b.server.did("LOGOFF") && b.server.did("END") && !b.server.did("ROLLBACK") && !b.db->is_open() && b.db->ping() == DbStatus::Closed);
        }
      }
    }
  }
  {
    Bench b;
    CHECK(b.connect() == DbStatus::Ok && b.db->dialect() == SqlDialect::Oracle && b.db->can_cancel() && !strcmp(b.db->driver_name(), "oracle") && b.driver.default_port() == 1521);
    CHECK(b.driver.handles_scheme("oracle") && !b.driver.handles_scheme("ora") && !strcmp(b.driver.login_fields().database_label, "Service") && !b.driver.login_fields().tls_negotiated);
  }
  {   // through the manager
    Bench b;
    DatabaseManager manager(b.a);
    CHECK(manager.add_driver(&b.driver));
    manager.set_transport(&b.transport);
    CHECK(manager.connect("oracle://scott:tiger@db.test/shop.test", &b.db, &b.error) == DbStatus::Ok);
  }
  for (const int verifier : {12, 11}) {   // a wrong password, which is never sent in the clear
    Bench b;
    b.server.verifier = verifier;
    ConnectionOptions o = options(b.a);
    o.password.assign("lion");
    CHECK(b.connect(o) == DbStatus::AuthFailed && str(b.error.message.view()).find("ORA-01017") != std::string::npos && str(b.error.sqlstate.view()) == "28000" && !b.db);
    CHECK(b.server.login["AUTH_PASSWORD"].size() == 64);
  }
  for (const char* password : {"", "fifteen letters", "sixteen letters!", "p\xC3\xA4sswort mit mehr als zweiunddreissig Zeichen"}) {
    Bench b;
    b.server.password = password;
    ConnectionOptions o = options(b.a);
    o.password.assign(password);
    CHECK(b.connect(o) == DbStatus::Ok);
  }
  {   // a server that does not know the password itself
    Bench b;
    b.server.lies = true;
    CHECK(b.connect() == DbStatus::AuthFailed && str(b.error.message.view()).find("did not show") != std::string::npos);
  }
  {
    Bench b;
    b.server.verifier = 10;
    CHECK(b.connect() == DbStatus::NotSupported && str(b.error.message.view()).find("10g") != std::string::npos);
  }
  {
    Bench b;
    b.server.rounds = 0;
    CHECK(b.connect() == DbStatus::Protocol);
  }
  for (const uint32_t code : {28000u, 28001u, 1045u}) {
    Bench b;
    b.server.login_error = code;
    b.server.login_text = "ORA-" + std::to_string(code) + ": no entry\n";
    CHECK(b.connect() == DbStatus::AuthFailed && str(b.error.message.view()) == "ORA-" + std::to_string(code) + ": no entry");
  }
  {   // refused before the password was asked for
    Bench b;
    b.server.login_error = 1017;
    CHECK(b.connect() == DbStatus::AuthFailed);
  }
  {
    Bench b;
    b.server.login_error = 28002;
    b.server.login_text = "ORA-28002: the password will expire within 7 days\n";
    CHECK(b.connect() == DbStatus::Ok && str(b.db->messages()) == "ORA-28002: the password will expire within 7 days\n");
  }
  for (const auto& [typed, name, mode] : std::vector<std::tuple<const char*, const char*, uint32_t>>{
           {"sys as sysdba", "sys", 0x20}, {" SYS  AS  SysOper ", "SYS", 0x40}, {"x as sysbackup", "x", 0x1000000}, {"bas sysdba", "bas sysdba", 0}, {"as sysdba", "as sysdba", 0}, {"\"a as b\" as sysdg", "\"a as b\"", 0x2000000}}) {
    Bench b;
    b.server.mode = mode;
    CHECK(b.connect(options(b.a, typed)) == DbStatus::Ok && b.server.login_user == name && b.server.login_mode == (0x101 | mode));
  }
  for (const auto& [typed, part] : std::vector<std::pair<const char*, const char*>>{{":XE", "(SID=XE)"}, {"sid:orcl", "(SID=orcl)"}, {"orcl", "(SERVICE_NAME=orcl)"}, {"", "(CONNECT_DATA=(CID="}}) {
    Bench b;
    CHECK(b.connect(options(b.a, "scott", typed)) == DbStatus::Ok && b.server.connect_string.find(part) != std::string::npos);
  }
  {   // a name that would change the connect string; nobody to log in; no random numbers
    Bench b;
    CHECK(b.connect(options(b.a, "scott", "x)(SERVER=dedicated")) == DbStatus::InvalidArgument && b.transport.opened.empty());
    CHECK(b.connect(options(b.a, " ")) == DbStatus::InvalidArgument);
    ConnectionOptions o = options(b.a);
    o.login = LoginKind::Windows;
    CHECK(b.connect(o) == DbStatus::NotSupported);
    b.random.works = false;
    CHECK(b.connect() == DbStatus::NotSupported);
    b.driver.set_random(nullptr);
    CHECK(b.connect() == DbStatus::NotSupported);
  }
  {   // a long name, which goes in a packet of its own
    Bench b;
    const std::string service(200, 's');
    CHECK(b.connect(options(b.a, "scott", service.c_str())) == DbStatus::Ok && b.server.connect_string.find(service) != std::string::npos);
  }
}

static void test_listener() {
  for (const auto& [text, part] : std::vector<std::pair<const char*, const char*>>{{"(DESCRIPTION=(TMP=)(VSNNUM=0)(ERR=12514)(ERROR_STACK=(ERROR=(CODE=12514)(EMFI=4))))", "ORA-12514"}, {"(DESCRIPTION=(ERR=12505))", "SID"}, {"nonsense", "refused"}}) {
    Bench b;
    b.server.refusal = text;
    CHECK(b.connect() == DbStatus::ConnectFailed && str(b.error.message.view()).find(part) != std::string::npos && str(b.error.detail.view()) == text);
  }
  for (const bool apart : {true, false}) {
    Bench b;
    FakeOracle other;
    b.transport.servers["node2.test:1530"] = &other;
    b.server.redirect = std::string("(ADDRESS=(PROTOCOL=tcp)(HOST=node2.test)(PORT=1530))") + '\0' + "(DESCRIPTION=(CONNECT_DATA=(SERVICE_NAME=elsewhere)))";
    b.server.redirect_apart = apart;
    CHECK(b.connect() == DbStatus::Ok && b.transport.opened == std::vector<std::string>({"db.test:1521", "node2.test:1530"}));
    CHECK(other.connect_string == "(DESCRIPTION=(CONNECT_DATA=(SERVICE_NAME=elsewhere)))" && other.connect_flags == 4 && b.server.connect_flags == 0 && other.complaints.empty() && b.transport.tls_starts == 0);
    b.db.reset();
  }
  {   // to a port with TLS, and round in circles
    Bench b;
    FakeOracle other;
    b.transport.servers["node2.test:2484"] = &other;
    b.server.redirect = std::string("(ADDRESS=(PROTOCOL=tcps)(HOST=node2.test)(PORT=2484))") + '\0' + "(X=)";
    CHECK(b.connect() == DbStatus::Ok && b.transport.tls_starts == 1 && b.db->encrypted());
    b.db.reset();
    b.server.redirect = std::string("(ADDRESS=(PROTOCOL=tcp)(HOST=db.test)(PORT=1521))") + '\0' + "(X=)";
    CHECK(b.connect() == DbStatus::ConnectFailed && b.transport.opened.size() == 2 + 11);
    for (const char* bad : {"(ADDRESS=(HOST=x)(PORT=1))", "", "(ADDRESS=(HOST=)(PORT=1))|y", "(ADDRESS=(HOST=x)(PORT=99999))|y", "(ADDRESS=(HOST=x))|y"}) {
      std::string text = bad;
      std::replace(text.begin(), text.end(), '|', '\0');
      b.server.redirect = text;
      if (text.empty()) continue;
      CHECK(b.connect() == DbStatus::Protocol);
    }
  }
  {
    Bench b;
    b.server.resends = 2;
    CHECK(b.connect() == DbStatus::Ok);
    b.server.resends = 1000;
    CHECK(b.connect() == DbStatus::ConnectFailed);
    // The listener hands the connection to another process: with TLS that one starts its own.
    b.server.resends = 1, b.server.resend_flags = 8;
    CHECK(b.connect() == DbStatus::Ok && b.transport.tls_starts == 0);
    b.server.resends = 1;
    ConnectionOptions o = options(b.a);
    o.tls = TlsMode::Require;
    CHECK(b.connect(o) == DbStatus::Ok && b.transport.tls_starts == 1 && b.transport.tls_restarts == 1 && b.db->encrypted());
    b.server.resends = 1;
    b.transport.restart_status = DbStatus::TlsFailed;
    CHECK(b.connect(o) == DbStatus::TlsFailed && b.transport.tls_restarts == 2 && str(b.error.message.view()) == "the second handshake failed");
  }
  {
    Bench b;
    b.server.version = 314;
    CHECK(b.connect() == DbStatus::NotSupported && str(b.error.message.view()).find("too old") != std::string::npos);
  }
  {
    Bench b;
    b.server.fast = false, b.server.fv = 6;
    CHECK(b.connect() == DbStatus::NotSupported);
  }
  {
    Bench b;
    b.server.needs_encryption = true;
    CHECK(b.connect() == DbStatus::NotSupported && str(b.error.message.view()).find("native network encryption") != std::string::npos);
  }
  {   // TLS from the first byte, when it is wanted
    Bench b;
    ConnectionOptions o = options(b.a);
    o.tls = TlsMode::Require;
    CHECK(b.connect(o) == DbStatus::Ok && b.transport.tls_starts == 1 && b.transport.framing == TlsFraming::None && b.db->encrypted());
    CHECK(b.server.connect_string.find("(PROTOCOL=tcps)") != std::string::npos && b.server.connect_string.find("(SECURITY=(SSL_SERVER_DN_MATCH=ON))") != std::string::npos);
    b.transport.tls_status = DbStatus::TlsFailed;
    UniquePointer<IConnection> none;
    CHECK(b.driver.connect(o, b.transport, &none, &b.error) == DbStatus::TlsFailed && !none);
    o.host.assign("nowhere.test");
    CHECK(b.driver.connect(o, b.transport, &none, &b.error) == DbStatus::ConnectFailed);
  }
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

static void test_types() {
  struct Case {
    ora::Column column;
    Bytes value;
    const char* text;   // nullptr for NULL
    DbType type;
  };
  const std::string e_acute = "caf\xC3\xA9 \xE2\x82\xAC";
  const auto of = [](uint8_t type, uint32_t size, int precision = 0, int scale = 0, uint8_t form = 0) {
    ora::Column c;
    c.name = "X", c.type = type, c.size = size, c.precision = precision, c.scale = scale, c.form = form;
    return c;
  };
  const auto object = [](const char* schema, const char* name) {
    ora::Column c;
    c.name = "O", c.type = ora::kObject, c.size = 2000, c.form = 0, c.schema = schema, c.type_name = name;
    return c;
  };
  const auto clr = [](const char* hex) { return ora::clr(ora::hex(hex)); };
  const Bytes empty = ora::u8(0);
  const std::string long_text(3000, 'x');
  const std::vector<Case> cases = {
      {of(ora::kNumber, 22, 10, 0), clr("C20218"), "123", DbType::Integer},
      {of(ora::kNumber, 22, 10, 2), clr("C10233"), "1.5", DbType::Decimal},
      {of(ora::kNumber, 22, 0, -127), clr("C033"), "0.5", DbType::Decimal},
      {of(ora::kNumber, 22, 38, 0), clr("C102"), "1", DbType::Decimal},
      {of(ora::kNumber, 22, 126, -127), clr("3D644E66"), "-123", DbType::Decimal},
      {of(ora::kNumber, 22), empty, nullptr, DbType::Decimal},
      {of(ora::kNumber, 0), "", nullptr, DbType::Decimal},   // SELECT NULL: nothing is sent
      {of(ora::kFloat, 4), clr("BF800000"), "1", DbType::Real},
      {of(ora::kDouble, 8), clr("4007FFFFFFFFFFFF"), "-1.5", DbType::Real},
      {of(ora::kVarchar, 100, 0, 0, 1), ora::clr(e_acute), e_acute.c_str(), DbType::Text},
      {of(ora::kVarchar, 100, 0, 0, 1), empty, nullptr, DbType::Text},
      {of(ora::kVarchar, 4000, 0, 0, 1), ora::clr(long_text), long_text.c_str(), DbType::Text},
      {of(ora::kChar, 10, 0, 0, 1), ora::clr("ab   "), "ab   ", DbType::Text},
      {of(ora::kVarchar, 100, 0, 0, 2), ora::clr(ora::wide("\xF0\x9F\x98\x80x")), "\xF0\x9F\x98\x80x", DbType::Text},
      {of(ora::kChar, 100, 0, 0, 2), ora::clr(ora::wide("n")), "n", DbType::Text},
      {of(ora::kLong, 0, 0, 0, 1), ora::long_value("a long story"), "a long story", DbType::Text},
      {of(ora::kLongRaw, 0), ora::long_value(ora::hex("00FF")), "\\x00ff", DbType::Bytes},
      {of(ora::kLong, 0, 0, 0, 1), empty + ora::sb(-1) + ora::ub(1405), nullptr, DbType::Text},
      {of(ora::kRaw, 16), clr("DEAD00BEEF"), "\\xdead00beef", DbType::Bytes},
      {of(ora::kDate, 7), clr("787C021D183C3C"), "2024-02-29 23:59:59", DbType::Timestamp},
      {of(ora::kTimestamp, 11, 0, 6), clr("787C021D183C3C075BCD15"), "2024-02-29 23:59:59.123456", DbType::Timestamp},
      {of(ora::kTimestamp, 11, 0, 3), clr("787C021D183C3C"), "2024-02-29 23:59:59.000", DbType::Timestamp},
      {of(ora::kTimestampTz, 13, 0, 0), clr("787C021D173C3C00000000163C"), "2024-03-01 00:59:59 +02:00", DbType::Timestamp},
      {of(ora::kTimestampLtz, 11, 0, 1), clr("787C021D183C3C1DCD6500"), "2024-02-29 23:59:59.5 +00:00", DbType::Timestamp},
      {of(ora::kIntervalDs, 11, 2, 6), clr("8000000546505A9DCD6500"), "5 10:20:30.5", DbType::Unknown},
      {of(ora::kIntervalYm, 5, 2, 0), clr("800000023F"), "2-03", DbType::Unknown},
      {of(ora::kRowid, 10), ora::rowid(73196, 4, 151, 0), "AAAR3sAAEAAAACXAAA", DbType::Text},
      {of(ora::kRowid, 10), empty, nullptr, DbType::Text},
      {of(ora::kUrowid, 4000), ora::clr("x") + clr("01 00011DEC 0004 00000097 0000"), "AAAR3sAAEAAAACXAAA", DbType::Text},
      {of(ora::kUrowid, 4000), empty, nullptr, DbType::Text},
      {of(ora::kBoolean, 1), clr("01"), "true", DbType::Boolean},
      {of(ora::kBoolean, 1), clr("00"), "false", DbType::Boolean},
      {object("MDSYS", "SDO_GEOMETRY"), ora::object_value("packed"), "(MDSYS.SDO_GEOMETRY)", DbType::Unknown},
      {object("MDSYS", "SDO_GEOMETRY"), ora::object_value(""), nullptr, DbType::Unknown},
      {object("SYS", "XMLTYPE"), ora::object_value(ora::hex("84 01 14 01 00000004") + "<a>1</a>" + ora::u8(0)), "<a>1</a>", DbType::Text},
      {object("SYS", "XMLTYPE"), ora::object_value(ora::hex("80 01 FE 00000020 02 0101 01 00100004 00000000") + "<b/>"), "<b/>", DbType::Text},
  };
  for (const int fv : {7, 13, 24}) {
    for (const Case& c : cases) {
      Bench b;
      b.server.fv = fv, b.server.marks_end = fv == 24;
      if (b.connect() != DbStatus::Ok) {
        CHECK(false);
        continue;
      }
      const ora::Column last = of(ora::kNumber, 22, 5, 0);   // (so that what was read too far or too short shows)
      b.give({c.column, last}, {c.value + clr("C102"), c.value + clr("C103")});
      const DbStatus s = b.run("SELECT x FROM t");
      const bool right = s == DbStatus::Ok && b.rows->row_count() == 2 && b.rows->is_null(1, 0) == !c.text && b.cell(1, 0) == (c.text ? c.text : "") && b.cell(1, 1) == "2" && b.cell(0, 1) == "1" && b.rows->column_type(0) == c.type;
      if (!right) printf("   type %d: \"%s\" (%s), not \"%s\"\n", c.column.type, b.rows ? b.cell(1, 0).c_str() : "-", b.message().c_str(), c.text ? c.text : "NULL");
      CHECK(right);
    }
  }
  {   // columns that are as in the row before are not sent, in either way of saying so
    Bench b;
    CHECK(b.connect() == DbStatus::Ok);
    const std::vector<ora::Column> columns(9, of(ora::kVarchar, 10, 0, 0, 1));
    b.server.answer = [&](const ora::Call&) {
      Bytes full;
      for (char c = 'a'; c < 'a' + 9; ++c) full += ora::clr(std::string(1, c));
      return ora::describe(columns, 24) + ora::row_header() + ora::row(full) + ora::bit_vector(2, ora::hex("0201")) + ora::row(ora::clr("B") + ora::clr("I")) + ora::row_header(ora::hex("0100")) + ora::row(ora::clr("A")) + ora::row(full) +
             b.server.end(0, "", 4, 9);
    };
    b.server.fetch = [&](uint32_t cursor, uint32_t) {
      CHECK(cursor == 9);
      return ora::row_header(ora::hex("0000")) + ora::row("") + b.server.end(1403, "ORA-01403: no data found\n", 5, 9);
    };
    CHECK(b.run("SELECT * FROM t") == DbStatus::Ok && b.rows->row_count() == 5);
    const auto line = [&](uint64_t r) {
      std::string s;
      for (uint32_t c = 0; c < 9; ++c) s += b.cell(r, c);
      return s;
    };
    CHECK(line(0) == "abcdefghi" && line(1) == "aBcdefghI" && line(2) == "ABcdefghI" && line(3) == "abcdefghi" && line(4) == "abcdefghi" && str(b.rows->command()) == "SELECT 5" && str(b.rows->column_name(0)) == "X");
    CHECK(b.db->ping() == DbStatus::Ok && b.server.did("CLOSE 9"));
  }
  {   // many rows, big packets, small packets
    for (const size_t limit : {size_t{8000}, size_t{50}, size_t{1 << 20}}) {
      Bench b;
      CHECK(b.connect() == DbStatus::Ok);
      b.server.packet_limit = limit;
      int given = 0;
      const auto rows = [&](int count) {
        Bytes m = ora::row_header();
        for (int i = 0; i < count; ++i) m += ora::row(ora::clr("row " + std::to_string(given)) + ora::clr(std::string(300, char('a' + (given + 1) % 26)))), ++given;
        return m;
      };
      b.server.answer = [&](const ora::Call& c) {
        CHECK(c.query && c.options == (0x1 | 0x20 | 0x40 | 0x8000) && c.iterations == 250);
        return ora::describe({of(ora::kVarchar, 100, 0, 0, 1), of(ora::kVarchar, 400, 0, 0, 1)}, 24) + rows(250) + b.server.end(0, "", 250, 3);
      };
      b.server.fetch = [&](uint32_t, uint32_t n) { return given < 1000 ? rows(int(n)) + b.server.end(0, "", uint64_t(given), 3) : rows(7) + b.server.end(1403, "ORA-01403: no data found\n", 1007, 3); };
      CHECK(b.run("SELECT a, b FROM t;") == DbStatus::Ok && b.rows->row_count() == 1007 && b.cell(1006, 0) == "row 1006" && b.cell(500, 1) == std::string(300, char('a' + 501 % 26)) && b.server.did("SELECT a, b FROM t"));
    }
  }
  {   // a type nobody knows
    Bench b;
    CHECK(b.connect() == DbStatus::Ok);
    b.give({of(99, 10)}, {ora::clr("x")});
    CHECK(b.run("SELECT x FROM t") == DbStatus::Protocol && !b.db->is_open());
  }
}

static void test_large_objects() {
  const auto column = [](uint8_t type, uint8_t form = 0) {
    ora::Column c;
    c.name = "L", c.type = type, c.size = 4000, c.form = form;
    return c;
  };
  {   // text and bytes come with the rows once that was asked for
    Bench b;
    CHECK(b.connect() == DbStatus::Ok);
    const Bytes image = oson();
    const std::vector<ora::Column> columns = {column(ora::kClob, 1), column(ora::kBlob), column(ora::kJson), column(ora::kVector), column(ora::kClob, 2)};
    b.server.lobs[1] = {"", false, false, false, false, false};
    b.server.answer = [&](const ora::Call& c) {
      if (c.defines.empty()) return ora::describe(columns, 24) + b.server.end(0, "", 0, 12);
      CHECK(c.cursor == 12 && c.options == (0x10 | 0x8000) && c.defines.size() == 5 && c.iterations == 250);
      CHECK(c.defines[0].type == ora::kLong && c.defines[0].form == 1 && c.defines[1].type == ora::kLongRaw && c.defines[1].form == 0 && c.defines[2].type == ora::kJson && c.defines[2].prefetch == 32u << 20 && c.defines[2].flags == 0x2000000 &&
            c.defines[3].prefetch == 1u << 20 && c.defines[4].form == 2);
      const Bytes l = b.server.locator(1);
      return ora::row_header() +
             ora::row(ora::long_value(std::string(5000, 'c')) + ora::long_value(ora::hex("0102")) + ora::inline_value(image, l) + ora::inline_value(ora::hex("DB0000000400000002 01FF"), l) + ora::long_value(ora::wide("\xC3\xBC"))) +
             ora::row(ora::u8(0) + ora::sb(-1) + ora::ub(1405) + ora::u8(0) + ora::sb(-1) + ora::ub(1405) + ora::ub(0) + ora::ub(0) + ora::long_value("")) + b.server.end(1403, "ORA-01403: no data found\n", 2, 12);
    };
    CHECK(b.run("SELECT * FROM docs") == DbStatus::Ok && b.rows->row_count() == 2 && b.cell(0, 0) == std::string(5000, 'c') && b.cell(0, 1) == "\\x0102" && b.cell(0, 2) == kOsonText && b.cell(0, 3) == "[1,-1]" && b.cell(0, 4) == "\xC3\xBC");
    CHECK(b.rows->is_null(1, 0) && b.rows->is_null(1, 1) && b.rows->is_null(1, 2) && b.rows->is_null(1, 3) && b.rows->column_type(2) == DbType::Json && b.rows->column_type(1) == DbType::Bytes);
    if (!b.message().empty()) printf("   %s\n", b.message().c_str());
  }
  {   // locators that come with the first rows, a file, one that is gone, and XML that is in a large object
    Bench b;
    CHECK(b.connect() == DbStatus::Ok);
    b.server.lobs[1] = {"small text \xE2\x82\xAC", true, false, false, false, false};
    b.server.lobs[2] = {ora::wide("wide \xE2\x82\xAC"), true, true, false, false, false};
    b.server.lobs[3] = {ora::hex("CAFE"), false, false, false, false, true};
    b.server.lobs[4] = {"gone", false, false, false, false, true};
    b.server.lobs[5] = {"<big/>", true, false, false, true, false};
    b.server.lobs[6] = {std::string((1 << 20) + 5, 'z'), true, false, false, true, false};
    b.server.lobs[7] = {"", true, false, false, false, false};
    ora::Column xml = column(ora::kObject);
    xml.schema = "SYS", xml.type_name = "XMLTYPE";
    const auto l = [&](int id) { return ora::lob_value(b.server.locator(id), 5); };
    b.give({column(ora::kClob, 1), column(ora::kBfile), xml}, {l(1) + ora::bfile_value(b.server.locator(3)) + ora::object_value(ora::hex("84 01 14 01 00000001") + b.server.locator(5)),
                                                                l(2) + ora::bfile_value(b.server.locator(4)) + ora::object_value(""), l(6) + ora::ub(0) + ora::object_value(""), l(7) + ora::ub(0) + ora::object_value("")});
    const DbStatus s = b.run("SELECT * FROM t");
    CHECK(s == DbStatus::Ok && b.cell(0, 0) == "small text \xE2\x82\xAC" && b.cell(0, 1) == "\\xcafe" && b.cell(0, 2) == "<big/>" && b.cell(1, 0) == "wide \xE2\x82\xAC" && b.cell(1, 1) == "(ORA-22288: file or LOB operation FILEOPEN failed)");
    CHECK(b.rows && b.cell(2, 0).size() == (1 << 20) + 5 && b.rows->is_null(2, 1) && b.cell(3, 0).empty() && !b.rows->is_null(3, 0) && b.server.did("CLOSE FILE") && b.db->last_error().status == DbStatus::Ok);
    CHECK(b.db->ping() == DbStatus::Ok && b.server.freed == 2);
  }
  {   // an object that is too large for the result
    Bench b;
    ConnectionOptions o = options(b.a);
    o.max_result_bytes = 100000;
    CHECK(b.connect(o) == DbStatus::Ok);
    b.server.lobs[1] = {std::string(200000, 'z'), true, false, false, false, false};
    b.give({column(ora::kClob, 1)}, {ora::lob_value(b.server.locator(1), 200000)});
    CHECK(b.run("SELECT * FROM t") == DbStatus::TooLarge && b.db->ping() == DbStatus::Ok);
  }
}

static void test_parameters() {
  {
    Bench b;
    CHECK(b.connect() == DbStatus::Ok);
    b.server.answer = [&](const ora::Call&) { return b.server.end(0, "", 3); };
    const std::string long_text(5000, 'L');
    const uint8_t raw[3] = {1, 0, 255};
    CHECK(b.run("INSERT INTO t VALUES (?, ?, ?, ?, ?, ?, ?, ?, '?')", {DbParam::from_int(-123), DbParam::from_text("h\xC3\xA9"), DbParam::from_text(StringView(long_text.data(), long_text.size())), DbParam(), DbParam::from_real(1.5),
                                                                          DbParam::from_bool(true), DbParam::from_bytes(ConstByteView(raw)), DbParam::from_text("")}) == DbStatus::Ok);
    const ora::Call& c = b.server.last;
    CHECK(c.sql == "INSERT INTO t VALUES (:1, :2, :3, :4, :5, :6, :7, :8, '?')" && c.binds.size() == 8 && c.options == (0x1 | 0x8 | 0x20 | 0x100 | 0x8000) && !c.query);
    CHECK(c.binds[0].type == ora::kNumber && c.binds[0].value == ora::hex("3D644E66") && c.binds[1].type == ora::kVarchar && c.binds[1].form == 1 && c.binds[1].value == "h\xC3\xA9" && c.binds[1].size == 3 && c.binds[2].value == long_text);
    CHECK(c.binds[3].null && c.binds[3].type == ora::kVarchar && c.binds[4].type == ora::kDouble && c.binds[4].value == ora::hex("BFF8000000000000") && c.binds[5].type == ora::kNumber && c.binds[5].value == ora::hex("C102") &&
          c.binds[6].type == ora::kRaw && c.binds[6].form == 0 && c.binds[6].value == ora::hex("0100FF") && c.binds[7].null);
    CHECK(b.rows->rows_affected() == 3 && str(b.rows->command()) == "INSERT 3" && b.rows->column_count() == 0);
    CHECK(b.run("SELECT ? FROM dual", {}) == DbStatus::InvalidArgument && b.message() == "the SQL has 1 parameter markers (?) but 0 values were given" && b.run("SELECT 1 FROM dual; SELECT ? FROM dual", {DbParam::from_int(1)}) == DbStatus::InvalidArgument);
    CHECK(b.run("SELECT '\xFF' FROM dual") == DbStatus::InvalidArgument && b.run("SELECT ? FROM dual", {DbParam::from_text("\xC3")}) == DbStatus::InvalidArgument && b.db->is_open());
    CHECK(b.run("") == DbStatus::Ok && b.rows && b.rows->column_count() == 0 && b.run("-- nothing") == DbStatus::Ok);
  }
  {   // a database that is not in UTF-8
    Bench b;
    b.server.charset = 178;
    CHECK(b.connect() == DbStatus::Ok);
    CHECK(b.run("UPDATE t SET a = ?, b = ?", {DbParam::from_text("plain"), DbParam::from_text("h\xC3\xA9")}) == DbStatus::Ok);
    CHECK(b.server.last.binds[0].form == 1 && b.server.last.binds[0].value == "plain" && b.server.last.binds[1].form == 2 && b.server.last.binds[1].value == ora::wide("h\xC3\xA9"));
  }
  {   // values from PL/SQL
    Bench b;
    CHECK(b.connect() == DbStatus::Ok);
    b.server.lobs[1] = {"x", true, false, false, false, false};
    b.server.answer = [&](const ora::Call& c) {
      CHECK(c.binds.size() == 4 && c.binds[1].type == ora::kBoolean && c.binds[1].value == ora::hex("0101") && c.binds[2].null && c.binds[2].size == 32767 && (c.options & 0x408) == 0x408 && !(c.options & 0x8000));
      CHECK(c.binds[3].type == ora::kClob && c.binds[3].value.size() == 40);
      return ora::u8(11) + ora::u8(0) + ora::ub(4) + ora::ub(0) + ora::ub(1) + ora::ub(0) + ora::ub(2) + "xy" + ora::ub(1) + "z" + ora::u8(48) + ora::u8(48) + ora::u8(16) + ora::u8(48) +
             ora::row(ora::clr(ora::hex("C106")) + ora::sb(0) + ora::u8(0) + ora::sb(-1) + ora::clr("done") + ora::sb(0) + ora::lob_value(c.binds[3].value, 3) + ora::sb(0)) + b.server.end();
    };
    const std::string big(40000, 'B');
    CHECK(b.run("BEGIN p(?, ?, ?, ?); END;", {DbParam::from_int(4), DbParam::from_bool(true), DbParam(), DbParam::from_text(StringView(big.data(), big.size()))}) == DbStatus::Ok);
    CHECK(b.rows && b.rows->row_count() == 1 && b.rows->column_count() == 4 && str(b.rows->column_name(0)) == ":1" && b.cell(0, 0) == "5" && b.rows->is_null(0, 1) && b.cell(0, 2) == "done" && b.cell(0, 3) == big && str(b.rows->command()) == "BEGIN");
    CHECK(b.server.did("BEGIN p(:1, :2, :3, :4); END; [commit]") && b.server.did("CREATE LOB") && b.server.did("WRITE 40000"));
    CHECK(b.db->ping() == DbStatus::Ok && b.server.freed == 1);
    if (!b.message().empty()) printf("   %s\n", b.message().c_str());
  }
  {   // RETURNING INTO
    Bench b;
    CHECK(b.connect() == DbStatus::Ok);
    b.server.answer = [&](const ora::Call& c) {
      CHECK(c.binds.size() == 3 && c.binds[0].given && !c.binds[1].given && c.binds[1].size == 4000);
      return ora::row(ora::ub(2) + ora::clr("10") + ora::sb(0) + ora::clr("11") + ora::sb(0) + ora::ub(2) + ora::clr("a") + ora::sb(0) + ora::u8(0) + ora::sb(0)) + b.server.end(0, "", 2);
    };
    CHECK(b.run("UPDATE t SET a = ? RETURNING id, b INTO ?, ?", {DbParam::from_int(1), DbParam(), DbParam()}) == DbStatus::Ok);
    CHECK(b.rows->row_count() == 2 && str(b.rows->column_name(1)) == ":3" && b.cell(0, 0) == "10" && b.cell(1, 0) == "11" && b.cell(0, 1) == "a" && b.rows->is_null(1, 1) && b.rows->rows_affected() == 2 && str(b.rows->command()) == "UPDATE 2");
    b.server.answer = [&](const ora::Call&) { return b.server.flush_rest(ora::row(ora::ub(0) + ora::ub(0)) + b.server.end(0, "", 0)); };
    CHECK(b.run("UPDATE t SET a = ? RETURNING id, b INTO ?, ?", {DbParam::from_int(1), DbParam(), DbParam()}) == DbStatus::Ok && b.rows->row_count() == 0 && b.server.did("GO ON"));
  }
  {   // a statement longer than a packet
    Bench b;
    CHECK(b.connect() == DbStatus::Ok);
    const std::string sql = "INSERT INTO t VALUES ('" + std::string(50000, 'q') + "')";
    CHECK(b.run(sql.c_str()) == DbStatus::Ok && b.server.last.sql == sql && b.server.largest_packet == 8192);
  }
}

static void test_session() {
  {   // what is committed, and when
    Bench b;
    CHECK(b.connect() == DbStatus::Ok);
    b.server.answer = [&](const ora::Call& c) {
      if (c.sql.compare(0, 6, "INSERT") == 0) b.server.in_transaction = true;
      if (c.sql.compare(0, 6, "CREATE") == 0 || c.sql == "COMMIT") b.server.in_transaction = false;
      const bool open = b.server.in_transaction && !(c.options & 0x100);
      ora::End e;
      e.open = open, e.rows = 1;
      return ora::end(e, 24);
    };
    CHECK(b.run("INSERT INTO t VALUES (1)") == DbStatus::Ok && b.server.did("INSERT INTO t VALUES (1) [commit]") && !b.db->in_transaction() && !b.server.did("COMMIT"));
    CHECK(b.db->begin() == DbStatus::Ok && b.db->in_transaction() && b.db->begin() == DbStatus::InvalidArgument && b.run("INSERT INTO t VALUES (2)") == DbStatus::Ok && b.server.did("INSERT INTO t VALUES (2)") && b.server.in_transaction);
    CHECK(b.db->commit() == DbStatus::Ok && !b.db->in_transaction() && b.server.did("COMMIT") && !b.server.in_transaction);
    b.server.log.clear();
    CHECK(b.db->begin() == DbStatus::Ok && b.run("INSERT INTO t VALUES (3)") == DbStatus::Ok && b.db->rollback() == DbStatus::Ok && b.server.did("ROLLBACK") && !b.db->in_transaction());
    CHECK(b.run("SET TRANSACTION READ ONLY") == DbStatus::Ok && b.db->in_transaction() && b.run("COMMIT") == DbStatus::Ok && !b.db->in_transaction());
    CHECK(b.db->begin() == DbStatus::Ok && b.run("CREATE TABLE x (a INT)") == DbStatus::Ok && !b.db->in_transaction() && str(b.rows->command()) == "CREATE TABLE");
    b.server.log.clear();
    b.server.answer = [&](const ora::Call&) { ora::End e; e.open = true; return ora::end(e, 24); };
    CHECK(b.run("LOCK TABLE t IN SHARE MODE") == DbStatus::Ok && b.server.did("COMMIT"));
    b.server.log.clear();
    b.server.answer = [&](const ora::Call&) { ora::End e; e.open = true, e.error = 1, e.text = "ORA-00001: unique constraint (SCOTT.PK) violated\n"; return ora::end(e, 24); };
    CHECK(b.run("INSERT INTO t VALUES (1)") == DbStatus::Server && b.message() == "ORA-00001: unique constraint (SCOTT.PK) violated" && str(b.db->last_error().sqlstate.view()) == "23000" && b.server.did("ROLLBACK") && b.detail().empty());
    b.server.log.clear();
    CHECK(b.db->begin() == DbStatus::Ok && b.run("INSERT INTO t VALUES (1)") == DbStatus::Server && !b.server.did("ROLLBACK") && b.db->in_transaction());
    b.server.commit_error = 2091;
    CHECK(b.db->commit() == DbStatus::Server && !b.db->in_transaction());
    b.server.commit_error = 0;
    CHECK(b.db->begin() == DbStatus::Ok && b.run("INSERT INTO t VALUES (1)") == DbStatus::Server);
    b.server.log.clear();
    b.db.reset();   // what is open is undone, not committed
    CHECK(b.server.log == std::vector<std::string>({"ROLLBACK", "LOGOFF", "END"}));
  }
  {   // errors and where they are
    Bench b;
    CHECK(b.connect() == DbStatus::Ok);
    const auto fails = [&](uint32_t code, const char* text, int position) {
      b.server.answer = [&b, code, text, position](const ora::Call&) {
        ora::End e;
        e.error = code, e.text = text, e.position = position, e.details = true, e.cursor = 5;
        return ora::end(e, 24);
      };
    };
    fails(942, "ORA-00942: table or view does not exist\n", 15);
    CHECK(b.run("SELECT *\nFROM  nothing") == DbStatus::Server && b.message() == "ORA-00942: table or view does not exist" && str(b.db->last_error().sqlstate.view()) == "42S02" && b.detail() == "at line 2, column 7");
    CHECK(b.run("SELECT ? FROM  nothing WHERE a = ?", {DbParam::from_int(1), DbParam::from_int(1)}) == DbStatus::Server && b.detail() == "at line 1, column 15");
    UniquePointer<IResultSet> none;
    b.server.answer = [&](const ora::Call& c) {
      ora::End e;
      if (c.sql != "bad one") return ora::end(e, 24);
      e.error = 900, e.text = "ORA-00900: invalid SQL statement\n";
      return ora::end(e, 24);
    };
    CHECK(b.db->execute("COMMIT;\n  bad one;\nCOMMIT", &none) == DbStatus::Server && b.detail() == "at line 2, column 3" && !none);
    fails(6550, "ORA-06550: line 1, column 7:\nPLS-00201: identifier 'P' must be declared\n", 6);
    CHECK(b.run("BEGIN p; END;") == DbStatus::Server && b.detail().empty() && b.server.did("BEGIN p; END; [commit]") && b.message().find("PLS-00201: identifier 'P' must be declared") != std::string::npos);
  }
  {   // what PL/SQL says
    Bench b;
    CHECK(b.connect() == DbStatus::Ok);
    b.server.output = {"hello", "", "world"};
    CHECK(b.run("begin x; end;\n/\n") == DbStatus::Ok && str(b.db->messages()) == "hello\n\nworld\n");
    b.server.output = {std::string(30000, 'a'), std::string(32767, 'b'), "c"};
    CHECK(b.run("begin x; end;") == DbStatus::Ok && str(b.db->messages()) == std::string(30000, 'a') + "\n" + std::string(32767, 'b') + "\nc\n");
    b.server.sessions["DECLARE l VARCHAR2(32767)"] = b.server.end(6502, "ORA-06502: no\n");
    CHECK(b.run("begin x; end;") == DbStatus::Ok && str(b.db->messages()).find("could not be read") != std::string::npos);
    b.server.sessions.clear();
    b.server.answer = [&](const ora::Call&) { return ora::warning(24344, "a warning\n") + b.server.end(); };
    CHECK(b.run("DROP TABLE t") == DbStatus::Ok && str(b.db->messages()) == "a warning\n");
  }
  {   // a procedure with mistakes in it
    Bench b;
    CHECK(b.connect() == DbStatus::Ok);
    b.server.answer = [&](const ora::Call& c) {
      ora::End e;
      if (c.sql.compare(0, 6, "SELECT") != 0) {
        CHECK(c.sql == "create or replace procedure \"Pay\" as begin x; end;");
        e.warning = 0x20;
        return ora::end(e, 24);
      }
      CHECK(c.binds.size() == 4 && c.binds[0].null && c.binds[1].value == "Pay" && c.binds[2].value == "PROCEDURE");
      ora::Column text, n;
      n.type = ora::kNumber, n.size = 22, n.form = 0;
      return ora::describe({text, n, n, text}, 24) + ora::row_header() + ora::row(ora::clr("PROCEDURE") + ora::clr(ora::hex("C104")) + ora::clr(ora::hex("C10A")) + ora::clr("PLS-00201: identifier 'X' must be declared\n")) +
             b.server.end(1403, "ORA-01403: no data found\n", 1, 4);
    };
    CHECK(b.run("create or replace procedure \"Pay\" as begin x; end;\n/") == DbStatus::Ok && str(b.db->messages()) == "PROCEDURE Pay, line 3, column 9: PLS-00201: identifier 'X' must be declared\n");
  }
  {   // a script, and every result of it: rows, results of PL/SQL, cursors inside of rows
    Bench b;
    CHECK(b.connect() == DbStatus::Ok);
    ora::Column text, cursor;
    text.name = "T", cursor.name = "C", cursor.type = ora::kCursor, cursor.size = 1, cursor.form = 0;
    b.server.answer = [&](const ora::Call& c) {
      const Bytes done = b.server.end(1403, "ORA-01403: no data found\n", 1, c.cursor ? c.cursor : 40);
      if (c.cursor) return ora::row_header() + ora::row(ora::clr("of cursor " + std::to_string(c.cursor))) + done;
      if (c.sql.compare(0, 6, "SELECT") == 0) {
        Bytes b2 = ora::describe({text, cursor}, 24) + ora::row_header();
        for (const uint32_t id : {51u, 52u}) b2 += ora::row(ora::clr("r") + ora::u8(1) + ora::describe_body({text}, 24) + ora::ub(id));
        return b2 + done;
      }
      if (c.sql.compare(0, 5, "BEGIN") == 0)
        return ora::u8(27) + ora::ub(2) + ora::u8(2) + "xx" + ora::describe_body({text}, 24) + ora::ub(61) + ora::u8(0) + ora::describe_body({text}, 24) + ora::ub(62) + b.server.end();
      return b.server.end(0, "", 1);
    };
    DbResultList all(b.a);
    CHECK(b.db->execute_all("INSERT INTO t VALUES (1);\nSELECT t, CURSOR(SELECT 1 FROM dual) FROM t;\nBEGIN p; END;\n/\nCOMMIT", &all) == DbStatus::Ok);
    std::string seen;
    for (uint64_t i = 0; i < all.count(); ++i) seen += str(all[i]->command()) + (all[i]->row_count() ? "=" + str(all[i]->text(0, 0)) : "") + "|";
    CHECK(seen == "INSERT 1|SELECT 2=r|SELECT 1=of cursor 51|SELECT 1=of cursor 52|BEGIN|SELECT 1=of cursor 61|SELECT 1=of cursor 62|COMMIT|");
    if (all.count() != 8) printf("   %s %s\n", seen.c_str(), b.message().c_str());
    CHECK(b.run("BEGIN p; END;") == DbStatus::Ok && b.rows->row_count() == 1 && b.cell(0, 0) == "of cursor 61");
    CHECK(b.db->ping() == DbStatus::Ok);
    for (const char* id : {"CLOSE 51", "CLOSE 52", "CLOSE 61", "CLOSE 62", "CLOSE 40"}) CHECK(b.server.did(id));
  }
  {   // the server breaks off in the middle of rows, and says why
    for (const int extra : {0, 2}) {
      Bench b;
      CHECK(b.connect() == DbStatus::Ok);
      ora::Column text;
      b.server.extra_resets = extra;
      b.server.answer = [&](const ora::Call&) {
        b.server.break_off = true;
        b.server.after_break = b.server.end(1722, "ORA-01722: invalid number\n", 1, 8);
        return ora::describe({text}, 24) + ora::row_header() + ora::row(ora::clr("x")) + ora::u8(7) + ora::u8(20) + "cut";
      };
      CHECK(b.run("SELECT a FROM t") == DbStatus::Server && b.message() == "ORA-01722: invalid number" && b.db->is_open() && b.db->ping() == DbStatus::Ok && b.server.did("CLOSE 8"));
    }
  }
  {   // numbers of calls go round after 255
    Bench b;
    CHECK(b.connect() == DbStatus::Ok);
    for (int i = 0; i < 600; ++i) CHECK(b.db->ping() == DbStatus::Ok);
  }
  {   // the server goes away, with and without a word
    Bench b;
    CHECK(b.connect() == DbStatus::Ok);
    b.server.before_packets = b.server.packet_of(14, ora::be16(8) + ora::be32(0) + ora::be32(2396));
    CHECK(b.db->ping() == DbStatus::ConnectionLost && b.message().find("idle") != std::string::npos && !b.db->is_open() && b.db->ping() == DbStatus::Closed);
    CHECK(b.connect() == DbStatus::Ok);
    b.server.before_packets = b.server.packet_of(14, ora::be16(9) + ora::be32(0) + ora::be32(0));   // (nothing that matters)
    CHECK(b.db->ping() == DbStatus::Ok);
    b.server.before_packets = b.server.packet_of(6, ora::be16(0x40));
    CHECK(b.db->ping() == DbStatus::ConnectionLost);
    CHECK(b.connect() == DbStatus::Ok);
    b.server.answers_calls = false, b.server.dropped = true;
    CHECK(b.db->ping() == DbStatus::ConnectionLost && !b.db->is_open());
  }
}

static void test_limits() {
  for (const bool many : {false, true}) {
    Bench b;
    ConnectionOptions o = options(b.a);
    o.max_result_bytes = 50000;
    CHECK(b.connect(o) == DbStatus::Ok);
    ora::Column text;
    text.size = 4000;
    int fetches = 0;
    const auto rows = [&] {
      Bytes m = ora::row_header();
      for (int i = 0; i < (many ? 10 : 100); ++i) m += ora::row(ora::clr(std::string(1000, 'x')));
      return m + b.server.end(0, "", 10, 6);
    };
    b.server.answer = [&](const ora::Call& c) { return c.sql == "SELECT 1" ? ora::describe({text}, 24) + ora::row_header() + ora::row(ora::clr("1")) + b.server.end(1403, "ORA-01403\n", 1, 7) : ora::describe({text}, 24) + rows(); };
    b.server.fetch = [&](uint32_t, uint32_t) { return ++fetches, rows(); };
    CHECK(b.run("SELECT * FROM t") == DbStatus::TooLarge && !b.rows && fetches < 10 && b.db->is_open());
    CHECK(b.run("SELECT 1") == DbStatus::Ok && b.cell(0, 0) == "1" && b.server.did("CLOSE 6"));
  }
}

static void test_cancelling() {
  for (const bool marks : {true, false}) {
    Bench b;
    b.server.marks_end = marks;
    CHECK(b.connect() == DbStatus::Ok);
    b.server.on_wait = [&] { b.db->request_cancel(); };
    b.server.hang = true;
    CHECK(b.run("BEGIN DBMS_SESSION.SLEEP(100); END;") == DbStatus::Cancelled && b.db->is_open() && b.server.markers_seen == 2);
    b.server.on_wait = nullptr;
    CHECK(b.db->ping() == DbStatus::Ok && b.run("DROP TABLE t") == DbStatus::Ok);
  }
  {   // too late: the answer was on its way. What the server then says about it must not become the answer to something else
    Bench b;
    CHECK(b.connect() == DbStatus::Ok);
    b.server.hang = true;
    bool once = false;
    b.server.ignore_interrupts = false;
    b.server.answers_calls = true;
    b.server.hang = false;
    b.server.answer = [&](const ora::Call&) {
      if (!once) once = true, b.db->request_cancel();
      return b.server.end(0, "", 1);
    };
    CHECK(b.run("DELETE FROM t") == DbStatus::Ok && str(b.rows->command()) == "DELETE 1" && b.server.did("PING"));
    CHECK(b.run("DELETE FROM t") == DbStatus::Ok && b.db->ping() == DbStatus::Ok);
  }
  {   // between two statements
    Bench b;
    CHECK(b.connect() == DbStatus::Ok);
    ora::Column text;
    b.server.answer = [&](const ora::Call&) { return ora::describe({text}, 24) + ora::row_header() + ora::row(ora::clr("a")) + b.server.end(0, "", 1, 5); };
    int n = 0;
    b.server.fetch = [&](uint32_t, uint32_t) {
      if (++n == 3) b.db->request_cancel();
      return ora::row_header() + ora::row(ora::clr("a")) + b.server.end(0, "", 1, 5);
    };
    CHECK(b.run("SELECT * FROM endless") == DbStatus::Cancelled && b.db->is_open() && n < 6 && b.db->ping() == DbStatus::Ok);
  }
  {   // it takes too long
    Bench b;
    ConnectionOptions o = options(b.a);
    o.query_timeout_ms = 1000;
    CHECK(b.connect(o) == DbStatus::Ok);
    b.server.hang = true;
    CHECK(b.run("SELECT 1 FROM dual") == DbStatus::Timeout && b.db->is_open());
    CHECK(b.db->ping() == DbStatus::Ok);
    b.server.hang = b.server.ignore_interrupts = true;   // and the server does not listen
    CHECK(b.run("SELECT 1 FROM dual") == DbStatus::Timeout && !b.db->is_open());
  }
}

static void test_catalog() {
  Bench b;
  CHECK(b.connect() == DbStatus::Ok);
  // What each question gives: rows of text, "~" for NULL. The first whose words are all in the SQL.
  struct Reply {
    std::vector<const char*> words;
    uint32_t width;
    std::vector<std::vector<std::string>> rows;
  };
  std::vector<Reply> replies;
  std::vector<std::string> given;
  bool metadata = false;
  b.server.answer = [&](const ora::Call& c) {
    given.clear();
    for (const ora::Bind& p : c.binds) given.push_back(p.value);
    if (c.sql.find("SET_TRANSFORM_PARAM") != std::string::npos) return metadata ? b.server.end() : b.server.end(6550, "ORA-06550: no\n");
    CHECK(c.sql.find("SELECT") == 0);
    const auto count = [&](const char* what) {
      int n = 0;
      for (size_t at = 0; (at = c.sql.find(what, at)) != std::string::npos; ++at) ++n;
      return n;
    };
    CHECK(count("(") == count(")") && count("'") % 2 == 0);
    for (const Reply& r : replies) {
      if (!std::all_of(r.words.begin(), r.words.end(), [&](const char* w) { return c.sql.find(w) != std::string::npos; })) continue;
      ora::Column text;
      text.size = 4000;
      Bytes m = ora::describe(std::vector<ora::Column>(r.width, text), 24) + ora::row_header();
      for (const auto& line : r.rows) {
        CHECK(line.size() == r.width);
        Bytes values;
        for (const std::string& v : line) values += v == "~" ? ora::u8(0) : ora::clr(v);
        m += ora::row(values);
      }
      return m + b.server.end(1403, "ORA-01403: no data found\n", r.rows.size(), 9);
    }
    ora::Column text;
    return ora::describe(std::vector<ora::Column>(12, text), 24) + b.server.end(1403, "ORA-01403: no data found\n", 0, 9);
  };
  const DbCatalogShape shape = b.db->catalog_shape();
  CHECK(shape.schemas && !shape.databases && !shape.cross_database && shape.objects.size() == 8 && shape.table_parts.size() == 5);
  String database(b.a), schema(b.a);
  replies = {{{"SERVICE_NAME", "CURRENT_SCHEMA"}, 2, {{"shop.test", "SCOTT"}}}};
  CHECK(b.db->current_scope(&database, &schema) == DbStatus::Ok && str(database.view()) == "shop.test" && str(schema.view()) == "SCOTT");
  DbObjectList list(b.a);
  DbScope scope;
  replies = {{{"ALL_USERS"}, 4, {{"SCOTT", "~", "~", "0"}, {"SYS", "~", "~", "1"}}}};
  CHECK(b.db->list_objects(DbObjectKind::Schema, scope, &list) == DbStatus::Ok && list.count() == 2 && str(list[1].name.view()) == "SYS" && list[1].system && !list[0].system);
  scope.schema = "SCOTT";
  for (const auto& [kind, word] : std::vector<std::pair<DbObjectKind, const char*>>{{DbObjectKind::Table, "ALL_ALL_TABLES"}, {DbObjectKind::View, "'VIEW'"}, {DbObjectKind::MaterializedView, "ALL_MVIEW_COMMENTS"}, {DbObjectKind::Sequence, "'SEQUENCE'"},
                                                                             {DbObjectKind::Function, "'FUNCTION'"}, {DbObjectKind::Procedure, "'PACKAGE'"}, {DbObjectKind::Type, "TYPECODE"}}) {
    replies = {{{word, "ORACLE_MAINTAINED", "o.OWNER = :1"}, 4, {{"THING", " detail", "a comment", "0"}}}};
    CHECK(b.db->list_objects(kind, scope, &list) == DbStatus::Ok && list.count() == 1 && list[0].kind == kind && str(list[0].detail.view()) == "detail" && str(list[0].comment.view()) == "a comment" && given == std::vector<std::string>({"SCOTT"}));
  }
  CHECK(b.db->list_objects(DbObjectKind::Event, scope, &list) == DbStatus::NotSupported && b.db->list_objects(DbObjectKind::Column, scope, &list) == DbStatus::InvalidArgument);
  scope.object = "EMP";
  const Reply columns = {{"ALL_TAB_COLS"}, 15, {{"ID", "NUMBER", "~", "22", "0", "~", "10", "0", "N", "NO", "BY DEFAULT", "~", "1", "the number", "NO"},
                                               {"NAME", "VARCHAR2", "~", "160", "40", "C", "~", "~", "N", "NO", "~", "'it''s' ", "0", "~", "NO"},
                                               {"PAY", "NUMBER", "~", "22", "0", "~", "10", "2", "Y", "NO", "~", "~", "0", "~", "NO"},
                                               {"ANY", "NUMBER", "~", "22", "0", "~", "~", "~", "Y", "NO", "~", "~", "0", "~", "NO"},
                                               {"WHOLE", "NUMBER", "~", "22", "0", "~", "~", "0", "Y", "NO", "~", "~", "0", "~", "NO"},
                                               {"TWICE", "NUMBER", "~", "22", "0", "~", "~", "~", "Y", "YES", "~", "\"PAY\"*2", "0", "~", "NO"},
                                               {"PLACE", "SDO_GEOMETRY", "MDSYS", "1", "0", "~", "~", "~", "Y", "NO", "~", "~", "0", "~", "NO"},
                                               {"DOC", "XMLTYPE", "SYS", "2000", "0", "~", "~", "~", "Y", "NO", "~", "~", "0", "~", "NO"},
                                               {"AT", "TIMESTAMP(6) WITH TIME ZONE", "~", "13", "0", "~", "~", "6", "Y", "NO", "~", "~", "0", "~", "NO"},
                                               {"KEY", "RAW", "~", "16", "0", "~", "~", "~", "Y", "NO", "~", "~", "0", "~", "NO"}}};
  const Reply keys = {{"'P', 'U', 'C'"}, 6, {{"PK_EMP", "P", "ID", "ENABLED", "USER NAME", "~"}, {"SYS_C1", "C", "NAME", "ENABLED", "GENERATED NAME", "\"NAME\" IS NOT NULL"}, {"CK_PAY", "C", "PAY", "DISABLED", "USER NAME", "pay > 0"},
                                            {"SYS_C2", "U", "NAME", "ENABLED", "GENERATED NAME", "~"}, {"SYS_C2", "U", "PAY", "ENABLED", "GENERATED NAME", "~"}}};
  const Reply foreign = {{"CONSTRAINT_TYPE = 'R'"}, 8, {{"FK_DEPT", "DEPT", "SCOTT", "DEPARTMENTS", "ID", "CASCADE", "ENABLED", "USER NAME"}, {"FK_DEPT", "SITE", "SCOTT", "DEPARTMENTS", "SITE", "CASCADE", "ENABLED", "USER NAME"}}};
  const Reply indexes = {{"ALL_IND_COLUMNS"}, 10, {{"IX_NAME", "SCOTT", "NORMAL", "UNIQUE", "VALID", "NAME", "ASC", "~", "EMP", "SCOTT"}, {"IX_NAME", "SCOTT", "NORMAL", "UNIQUE", "VALID", "SYS_NC1$", "DESC", "\"PAY\"", "EMP", "SCOTT"},
                                                  {"IX_UP", "SCOTT", "FUNCTION-BASED BITMAP", "NONUNIQUE", "UNUSABLE", "SYS_NC2$", "ASC", "UPPER(\"NAME\")", "EMP", "SCOTT"}}};
  const Reply comments = {{"ALL_TAB_COMMENTS", "IS NOT NULL"}, 1, {{"it's staff"}}};
  const Reply column_comments = {{"m.COLUMN_NAME, m.COMMENTS"}, 2, {{"ID", "the number"}}};
  replies = {columns};
  CHECK(b.db->list_objects(DbObjectKind::Column, scope, &list) == DbStatus::Ok && list.count() == 10 && given == std::vector<std::string>({"SCOTT", "EMP"}));
  std::string seen;
  for (const DbObject& o : list) seen += str(o.detail.view()) + (o.nullable ? "" : "!") + (o.primary_key ? "*" : "") + "|";
  CHECK(seen == "NUMBER(10)!*|VARCHAR2(40 CHAR)!|NUMBER(10,2)|NUMBER|NUMBER(*,0)|NUMBER|MDSYS.SDO_GEOMETRY|XMLTYPE|TIMESTAMP(6) WITH TIME ZONE|RAW(16)|");
  const auto details = [&](DbObjectKind kind) {
    std::string s;
    CHECK(b.db->list_objects(kind, scope, &list) == DbStatus::Ok);
    for (const DbObject& o : list) s += str(o.name.view()) + ": " + str(o.detail.view()) + "|";
    return s;
  };
  replies = {keys};
  CHECK(details(DbObjectKind::Key) == "PK_EMP: PRIMARY KEY (ID)|CK_PAY: CHECK (pay > 0) (disabled)|SYS_C2: UNIQUE (NAME, PAY)|");
  replies = {foreign};
  CHECK(details(DbObjectKind::ForeignKey) == "FK_DEPT: (DEPT, SITE) -> SCOTT.DEPARTMENTS (ID, SITE)|");
  replies = {indexes};
  CHECK(details(DbObjectKind::Index) == "IX_NAME: unique (NAME, \"PAY\" DESC)|IX_UP: bitmap (UPPER(\"NAME\")) (unusable)|");
  replies = {{{"ALL_TRIGGERS", "t.TABLE_OWNER = :1 AND t.TABLE_NAME = :2"}, 6, {{"TR", "BEFORE EACH ROW", "INSERT OR UPDATE", "EMP", "DISABLED", "0"}}}};
  CHECK(details(DbObjectKind::Trigger) == "TR: BEFORE EACH ROW INSERT OR UPDATE (disabled)|");
  scope.object = StringView();
  replies = {{{"ALL_TRIGGERS", "t.OWNER = :1"}, 6, {{"TR", "BEFORE EACH ROW", "INSERT", "EMP", "ENABLED", "0"}, {"LOGON", "AFTER EVENT", "LOGON ", "~", "ENABLED", "1"}}}};
  CHECK(details(DbObjectKind::Trigger) == "TR: BEFORE EACH ROW INSERT ON EMP|LOGON: AFTER EVENT LOGON|" && list[1].system);

  // Definitions, put together here because DBMS_METADATA may not be used.
  String text(b.a);
  scope.object = "EMP";
  replies = {comments, column_comments, {{"t.DURATION"}, 3, {{"N", "~", "~"}}}, columns, keys, foreign, indexes};
  CHECK(b.db->object_definition(DbObjectKind::Table, scope, &text) == DbStatus::Ok);
  const char* const table =
      "CREATE TABLE \"SCOTT\".\"EMP\" (\n    \"ID\" NUMBER(10) GENERATED BY DEFAULT AS IDENTITY,\n    \"NAME\" VARCHAR2(40 CHAR) DEFAULT 'it''s' NOT NULL,\n    \"PAY\" NUMBER(10,2),\n    \"ANY\" NUMBER,\n    \"WHOLE\" NUMBER(*,0),\n"
      "    \"TWICE\" NUMBER GENERATED ALWAYS AS (\"PAY\"*2) VIRTUAL,\n    \"PLACE\" \"MDSYS\".\"SDO_GEOMETRY\",\n    \"DOC\" XMLTYPE,\n    \"AT\" TIMESTAMP(6) WITH TIME ZONE,\n    \"KEY\" RAW(16),\n"
      "    CONSTRAINT \"PK_EMP\" PRIMARY KEY (\"ID\"),\n    CONSTRAINT \"CK_PAY\" CHECK (pay > 0) DISABLE,\n    UNIQUE (\"NAME\", \"PAY\"),\n"
      "    CONSTRAINT \"FK_DEPT\" FOREIGN KEY (\"DEPT\", \"SITE\") REFERENCES \"SCOTT\".\"DEPARTMENTS\" (\"ID\", \"SITE\") ON DELETE CASCADE\n);\n"
      "CREATE UNIQUE INDEX \"SCOTT\".\"IX_NAME\" ON \"SCOTT\".\"EMP\" (\"NAME\", \"PAY\" DESC);\nCREATE BITMAP INDEX \"SCOTT\".\"IX_UP\" ON \"SCOTT\".\"EMP\" (UPPER(\"NAME\"));\n"
      "COMMENT ON TABLE \"SCOTT\".\"EMP\" IS 'it''s staff';\nCOMMENT ON COLUMN \"SCOTT\".\"EMP\".\"ID\" IS 'the number';\n";
  CHECK(str(text.view()) == table);
  if (str(text.view()) != table) printf("%s\n%s\n", text.c_str(), b.message().c_str());
  const auto defined = [&](DbObjectKind kind, const char* name, std::vector<Reply> with) {
    replies = std::move(with);
    scope.object = name;
    const DbStatus s = b.db->object_definition(kind, scope, &text);
    return s == DbStatus::Ok ? str(text.view()) : s == DbStatus::InvalidArgument ? "(none)" : "(" + b.message() + ")";
  };
  CHECK(defined(DbObjectKind::View, "V", {{{"ALL_VIEWS"}, 2, {{"N", "select id from emp\n"}}}, {{"ALL_TAB_COLS"}, 15, {columns.rows[0]}}}) == "CREATE OR REPLACE VIEW \"SCOTT\".\"V\" (\"ID\") AS\nselect id from emp;\n");
  // (the server gives an empty text to those who may not see it)
  CHECK(defined(DbObjectKind::View, "V", {{{"ALL_VIEWS"}, 2, {{"N", "~"}}}}) == "(the server does not show the text of this object: you have no right to see it)");
  CHECK(defined(DbObjectKind::MaterializedView, "M", {{{"v.QUERY"}, 3, {{"FORCE", "DEMAND", "~"}}}}) == "(the server does not show the text of this object: you have no right to see it)");
  // Identities and defaults of each kind.
  const Reply kinds = {{"ALL_TAB_COLS"}, 15, {{"A", "NUMBER", "~", "22", "0", "~", "~", "~", "N", "NO", "ALWAYS", "~", "0", "~", "NO"},
                                             {"B", "NUMBER", "~", "22", "0", "~", "~", "~", "N", "NO", "BY DEFAULT", "~", "0", "~", "YES"},
                                             {"C", "NUMBER", "~", "22", "0", "~", "~", "~", "N", "NO", "~", "3", "0", "~", "YES"}}};
  CHECK(defined(DbObjectKind::Table, "T", {{{"ALL_TAB_COMMENTS", "IS NOT NULL"}, 1, {}}, {{"m.COLUMN_NAME, m.COMMENTS"}, 2, {}}, {{"t.DURATION"}, 3, {{"N", "~", "~"}}}, kinds, {{"'P', 'U', 'C'"}, 6, {}},
                                           {{"CONSTRAINT_TYPE = 'R'"}, 8, {}}, {{"ALL_IND_COLUMNS"}, 10, {}}}) ==
        "CREATE TABLE \"SCOTT\".\"T\" (\n    \"A\" NUMBER GENERATED ALWAYS AS IDENTITY NOT NULL,\n    \"B\" NUMBER GENERATED BY DEFAULT ON NULL AS IDENTITY NOT NULL,\n    \"C\" NUMBER DEFAULT ON NULL 3 NOT NULL\n);\n");
  CHECK(defined(DbObjectKind::MaterializedView, "M", {{{"v.QUERY"}, 3, {{"FORCE", "DEMAND", "select 1 from dual"}}}}) == "CREATE MATERIALIZED VIEW \"SCOTT\".\"M\" REFRESH FORCE ON DEMAND AS\nselect 1 from dual;\n");
  CHECK(defined(DbObjectKind::Sequence, "S", {{{"ALL_SEQUENCES"}, 7, {{"41", "1", "1", "9999", "N", "20", "N"}}}}) == "CREATE SEQUENCE \"SCOTT\".\"S\" START WITH 41 INCREMENT BY 1 MINVALUE 1 MAXVALUE 9999 NOCYCLE CACHE 20 NOORDER;\n");
  CHECK(defined(DbObjectKind::Procedure, "PK", {{{"o.OBJECT_TYPE FROM"}, 1, {{"PACKAGE"}}}, {{"ALL_SOURCE"}, 2, {{"PACKAGE", "package pk as\n"}, {"PACKAGE", "end;"}, {"PACKAGE BODY", "package body pk as\n"}, {"PACKAGE BODY", "end;\n"}}}}) ==
        "CREATE OR REPLACE package pk as\nend;\n/\nCREATE OR REPLACE package body pk as\nend;\n/\n" && given == std::vector<std::string>({"SCOTT", "PK", "PACKAGE", "PACKAGE BODY"}));
  CHECK(defined(DbObjectKind::Key, "PK_EMP", {{{"k.CONSTRAINT_TYPE, k.TABLE_NAME"}, 2, {{"P", "EMP"}}}, keys}) == "ALTER TABLE \"SCOTT\".\"EMP\" ADD CONSTRAINT \"PK_EMP\" PRIMARY KEY (\"ID\");\n");
  CHECK(defined(DbObjectKind::Index, "IX_NAME", {{{"i.INDEX_NAME = :2"}, 10, {indexes.rows[0]}}}) == "CREATE UNIQUE INDEX \"SCOTT\".\"IX_NAME\" ON \"SCOTT\".\"EMP\" (\"NAME\");\n");
  for (const DbObjectKind kind : {DbObjectKind::Table, DbObjectKind::View, DbObjectKind::MaterializedView, DbObjectKind::Sequence, DbObjectKind::Function, DbObjectKind::Procedure, DbObjectKind::Trigger, DbObjectKind::Type, DbObjectKind::Key,
                                  DbObjectKind::ForeignKey, DbObjectKind::Index})
    CHECK(defined(kind, "NONE", {}) == "(none)" && text.empty());
  metadata = true;
  const Reply ddl = {{"GET_DDL"}, 1, {{"\n  CREATE TABLE \"SCOTT\".\"EMP\" ... ;"}}};
  CHECK(defined(DbObjectKind::Table, "EMP", {ddl, comments}) == "CREATE TABLE \"SCOTT\".\"EMP\" ... ;\nCOMMENT ON TABLE \"SCOTT\".\"EMP\" IS 'it''s staff';\n");
  CHECK(defined(DbObjectKind::Trigger, "TR", {ddl}) == "CREATE TABLE \"SCOTT\".\"EMP\" ... ;\n" && given == std::vector<std::string>({"TRIGGER", "TR", "SCOTT"}));
  CHECK(defined(DbObjectKind::Column, "X", {}) == "(there is no statement that makes only this)");

  scope.schema = "My\"Schema", scope.object = "T";
  CHECK(b.db->select_statement(DbObjectKind::Table, scope, 100, &text) && str(text.view()) == "SELECT * FROM \"My\"\"Schema\".\"T\" FETCH FIRST 100 ROWS ONLY" && !b.db->select_statement(DbObjectKind::Procedure, scope, 1, &text));
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Broken bytes. Whatever comes, the driver must come to an end, stay within its memory and free it all (the sanitizers watch).

static std::vector<Bytes> all_answers(Bench& b) {
  ora::Column text, cursor, clob, json, xml, rowid, urowid, number, when, vec, lng;
  cursor.type = ora::kCursor, clob.type = ora::kClob, json.type = ora::kJson, xml.type = ora::kObject, xml.schema = "SYS", xml.type_name = "XMLTYPE", rowid.type = ora::kRowid, urowid.type = ora::kUrowid, number.type = ora::kNumber;
  when.type = ora::kTimestampTz, vec.type = ora::kVector, lng.type = ora::kLong;
  b.server.lobs[1] = {"lob", true, false, false, false, false};
  const Bytes l = b.server.locator(1), done = b.server.end(1403, "ORA-01403: no data found\n", 2, 7);
  ora::End e;
  e.error = 942, e.text = "ORA-00942: table or view does not exist\n", e.details = true, e.position = 3;
  return {
      ora::describe({text, number, when, rowid, urowid, lng}, 24) + ora::row_header() +
          ora::row(ora::clr("abc") + ora::clr(ora::hex("C20218")) + ora::clr(ora::hex("787C021D173C3C00000000163C")) + ora::rowid(1, 2, 3, 4) + ora::clr("x") + ora::clr(ora::hex("0200112233")) + ora::long_value("long")) +
          ora::bit_vector(1, ora::hex("01")) + ora::row(ora::clr("def")) + done,
      ora::describe({clob, json, xml, vec}, 24) + ora::row_header() + ora::row(ora::lob_value(l, 3) + ora::inline_value(oson(), l) + ora::object_value(ora::hex("84 01 14 01 00000004") + "<a/>") + ora::inline_value(ora::hex("DB0000000400000002 01FF"), l)) + done,
      ora::describe({cursor}, 24) + ora::row_header() + ora::row(ora::u8(1) + ora::describe_body({text}, 24) + ora::ub(51)) + done,
      ora::end(e, 24),
      ora::warning(1, "w") + ora::u8(27) + ora::ub(1) + ora::u8(0) + ora::describe_body({text}, 24) + ora::ub(61) + b.server.end(),
      // what a server says about the session: of every kind
      ora::u8(23) + ora::u8(5) + ora::ub(1) + ora::u8(1) + ora::ub(1) + ora::u8(1) + ora::ub(3) + ora::clr("HR") + ora::ub(0) + ora::ub(168) + ora::ub(0) + ora::u8(23) + ora::u8(2) + ora::ub(1) + ora::clr("trace") + ora::u8(23) + ora::u8(7) +
          ora::counted("x") + ora::u8(23) + ora::u8(1) + ora::u8(23) + ora::u8(9) + ora::ub(1) + ora::u8(0) + ora::u8(23) + ora::u8(10) + ora::ub(1) + ora::u8(0) + ora::ub(1) + ora::ub(2) + ora::ub(3) + ora::u8(23) + ora::u8(8) + ora::ub(1) +
          ora::u8(0) + ora::ub(1) + ora::ub(1) + ora::u8(0) + ora::counted("ltxid") + ora::u8(23) + ora::u8(4) + ora::ub(1) + ora::u8(0) + ora::ub(0) + ora::ub(1) + ora::ub(99) + ora::ub(5) + ora::u8(33) + ora::ub(0) + ora::u8(8) + ora::ub(2) +
          ora::ub(1) + ora::ub(2) + ora::ub(1) + "z" + ora::ub(1) + ora::ub(0) + ora::ub(1) + ora::clr("v") + ora::ub(9) + ora::ub(0) + b.server.end(0, "", 1),
  };
}

static void test_broken_bytes() {
  size_t kinds = 0;
  {
    Bench b;
    kinds = all_answers(b).size();
  }
  for (size_t kind = 0; kind < kinds; ++kind) {
    Bench whole;
    whole.may_complain = true;
    CHECK(whole.connect() == DbStatus::Ok);
    const Bytes good = all_answers(whole)[kind];
    const char* const sql = "SELECT a FROM t";
    // Split at every byte: the same answer.
    std::string first;
    for (size_t limit = 1; limit < 40; ++limit) {
      whole.server.packet_limit = limit;
      whole.server.answer = [&](const ora::Call& c) { return c.cursor ? whole.server.end(1403, "ORA-01403\n", 0, c.cursor) : good; };
      const DbStatus s = whole.run(sql);
      const std::string now = std::to_string(int(s)) + (s == DbStatus::Ok && whole.rows->column_count() ? whole.cell(0, 0) + whole.cell(1, 0) : "") + whole.message();
      if (limit == 1) first = now;
      CHECK(now == first && (s == DbStatus::Ok) == (kind != 3));
      if (s != DbStatus::Ok && kind != 3) {
        printf("   answer %zu: %s\n", kind, now.c_str());
        break;
      }
    }
    if (kind == 5) CHECK(whole.server.complaints.empty());
    // Cut short: with the end of the connection behind it, or with the mark of an end that is none.
    for (size_t n = 0; n < good.size(); ++n) {
      for (const bool drop : {true, false}) {
        Bench b;
        b.may_complain = true;
        CHECK(b.connect() == DbStatus::Ok);
        if (b.server.lobs.empty()) (void)all_answers(b);
        b.server.answer = [&](const ora::Call& c) {
          if (c.cursor) return b.server.end(1403, "ORA-01403\n", 0, c.cursor);
          if (!drop) return good.substr(0, n);
          b.server.send(good.substr(0, n), false);
          b.server.dropped = true, b.server.answers_calls = false;
          return Bytes();
        };
        const DbStatus s = b.run(sql);
        if (drop) CHECK(s == DbStatus::ConnectionLost && !b.db->is_open());
        b.rows.reset(), b.db.reset();
      }
    }
    // Every bit the other way round.
    for (size_t bit = 0; bit < good.size() * 8; ++bit) {
      Bench b;
      b.may_complain = true;
      ConnectionOptions o = options(b.a);
      o.query_timeout_ms = 500;
      CHECK(b.connect(o) == DbStatus::Ok);
      (void)all_answers(b);
      int answers = 0;
      b.server.answer = [&](const ora::Call& c) {
        if (c.cursor || ++answers > 1) return b.server.end(1403, "ORA-01403\n", 0, 1);
        Bytes bad = good;
        bad[bit / 8] = char(bad[bit / 8] ^ (1 << (bit % 8)));
        return bad;
      };
      b.server.fetch = [&](uint32_t, uint32_t) { return b.server.end(1403, "ORA-01403\n", 0, 1); };
      DbResultList all(b.a);
      (void)b.db->execute_all(sql, &all);
      b.db.reset();
    }
  }
  // The login: every byte of what the server says cut off or changed.
  Bytes login;
  {
    Bench b;
    CHECK(b.connect() == DbStatus::Ok);
    login = b.server.out;
  }
  struct Replay : FakeOracle {};
  for (size_t i = 0; i < login.size(); ++i) {
    for (const int how : {0, 1, 2}) {
      // (a server that says the same whatever it is asked: with the same random numbers the client asks the same)
      Bench b;
      b.may_complain = true;
      ConnectionOptions o = options(b.a);
      o.connect_timeout_ms = o.query_timeout_ms = 500;
      Bytes bad = how == 0 ? login.substr(0, i) : login;
      if (how) bad[i] = char(bad[i] ^ (how == 1 ? 0x01 : 0x80));
      struct Fixed final : IDatabaseTransport {
        FakeTransport* under;
        FakeOracle* server;
        const Bytes* bytes;
        DbStatus open(const Endpoint& e, const TlsProbe* p, UniquePointer<stream::IStream>* s, bool* encrypted, DbError* error) override {
          const DbStatus status = under->open(e, p, s, encrypted, error);
          server->out = *bytes;
          server->dropped = true;   // (it takes no notice of what comes)
          return status;
        }
        bool can_encrypt() const override { return false; }
      } fixed;
      fixed.under = &b.transport, fixed.server = &b.server, fixed.bytes = &bad;
      const DbStatus s = b.driver.connect(o, fixed, &b.db, &b.error);
      // (after the login the session is set up with two calls that may fail, but the connection must still be there)
      if (how == 0 && s == DbStatus::Ok) CHECK(i == login.size());
      b.db.reset();
    }
  }
}

static void test_no_memory() {
  int worked = 0;
  for (int n = 0; n < 3000 && worked < 3; ++n) {
    Bench b;
    b.may_complain = true;
    const ConnectionOptions o = options(b.a);
    b.a.fail_after = n;
    const DbStatus s = b.connect(o);
    b.a.fail_after = -1;
    CHECK(s == DbStatus::Ok ? b.db && b.db->is_open() : !b.db);
    worked += s == DbStatus::Ok;
    b.db.reset();
  }
  CHECK(worked == 3);
  for (size_t kind = 0; kind < 6; ++kind) {
    worked = 0;
    for (int n = 0; n < 3000 && worked < 3; ++n) {
      Bench b;
      b.may_complain = true;
      CHECK(b.connect() == DbStatus::Ok);
      const Bytes good = all_answers(b)[kind];
      b.server.answer = [&](const ora::Call& c) { return c.cursor ? b.server.end(1403, "ORA-01403\n", 0, c.cursor) : good; };
      const std::string big(40000, 'x');
      const DbParam params[2] = {DbParam::from_text(StringView(big.data(), big.size())), DbParam::from_int(7)};
      DbResultList all(b.a);
      b.a.fail_after = n;
      const DbStatus s = kind == 4 ? b.db->execute("BEGIN p(?, ?); END;", ArrayView<const DbParam>(params), &b.rows) : b.db->execute_all("SELECT a FROM t", &all);
      b.a.fail_after = -1;
      CHECK(s == DbStatus::Ok || s == DbStatus::OutOfMemory || (kind == 3 && s == DbStatus::Server));
      worked += s != DbStatus::OutOfMemory;
      if (b.db->is_open()) CHECK(b.db->ping() == DbStatus::Ok);
      b.rows.reset(), b.db.reset();
      all.clear();
    }
    CHECK(worked == 3);
  }
}

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_text();
  test_values();
  test_json();
  test_login();
  test_listener();
  test_types();
  test_large_objects();
  test_parameters();
  test_session();
  test_limits();
  test_cancelling();
  test_catalog();
  test_broken_bytes();
  test_no_memory();
  if (g_failed) {
    printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  printf("OracleTest passed\n");
  return 0;
}
