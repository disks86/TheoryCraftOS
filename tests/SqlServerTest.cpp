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

// Host-side tests of the SQL Server driver against a pretend server written from [MS-TDS] (tests/FakeSqlServer.hpp): the greeting and what comes of it for
// encryption, the bytes of the login, every type of column in every form it is sent in, several results and errors in a batch, parameters, transactions,
// messages, limits, cancelling and running out of time, Azure's redirects, the catalog and the statements made from it; then answers cut short at every
// byte, split at every byte and with every bit flipped.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <algorithm>
#include <charconv>
#include <string>
#include <vector>
#include "Database/DatabaseManager.hpp"
#include "Database/NumberText.hpp"
#include "Database/SqlServer/SqlServerConnection.hpp"
#include "Database/SqlServer/SqlServerDriver.hpp"
#include "Stream/StreamBase.hpp"
#include "FakeSqlServer.hpp"
#include "FakeWindowsLogin.hpp"

using namespace database;
using database::sqlserver::SqlServerDriver;
using database::sqlserver::SqlServerConnection;
using database::sqlserver::translate_markers;
using database::sqlserver::append_statement_name;
using database::sqlserver::valid_utf8;
using database::sqlserver::Collation;
using database::sqlserver::code_page_of;
using database::sqlserver::append_code_page_text;
using database::sqlserver::append_shortest;
using database::sqlserver::TdsType;
using database::sqlserver::ValueForm;
using database::sqlserver::append_value;
using database::sqlserver::ValueText;
using tds::Bytes;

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

// The client's end of a connection to the pretend server.
struct FakeStream final : stream::StreamBase {
  explicit FakeStream(FakeSqlServer* s, size_t most = ~size_t{0}) : server(s), piece(most) {}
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
  FakeSqlServer* server;
  size_t position = 0, piece;
};

struct FakeTransport final : IDatabaseTransport {
  explicit FakeTransport(allocators::IAllocator& a) : allocator(&a) {}
  allocators::IAllocator* allocator;
  std::map<std::string, FakeSqlServer*> servers;   // by "host:port"
  std::vector<std::string> opened;
  bool tls = false;
  int tls_starts = 0;
  std::string tls_host;
  TlsFraming framing = TlsFraming::None;
  DbStatus tls_status = DbStatus::Ok;
  std::string alpn, unique;   // the protocol asked for, and the channel binding of its TLS
  // The directory of instances: what is asked and answered.
  std::vector<std::string> asked;
  int lost = 0;               // datagrams that get no answer before one does
  std::string directory;      // the answer, whole
  DbStatus datagram(StringView host, uint16_t port, ConstByteView request, uint32_t, ByteBuffer* reply) override {
    if (directory.empty()) return DbStatus::NotSupported;
    asked.push_back(str(host) + ":" + std::to_string(port) + " " + std::string(reinterpret_cast<const char*>(request.data()), request.size()));
    if (lost-- > 0) return DbStatus::Timeout;
    return reply->append(ConstByteView(reinterpret_cast<const uint8_t*>(directory.data()), directory.size())) ? DbStatus::Ok : DbStatus::OutOfMemory;
  }
  size_t piece = ~size_t{0};
  DbStatus open(const Endpoint& e, const TlsProbe* probe, UniquePointer<stream::IStream>* out, bool* encrypted, DbError* error) override {
    const std::string where = str(e.host) + ":" + std::to_string(e.port);
    opened.push_back(where);
    CHECK(!probe);
    *encrypted = false;
    const auto found = servers.find(where);
    if (found == servers.end()) {
      if (error) error->set(DbStatus::ConnectFailed, "nobody there");
      return DbStatus::ConnectFailed;
    }
    found->second->fresh();
    *out = UniquePointer<stream::IStream>(UniquePointer<FakeStream>::make(*allocator, found->second, piece));
    return DbStatus::Ok;
  }
  bool can_encrypt() const override { return tls; }
  DbStatus start_tls(const Endpoint& e, TlsFraming f, UniquePointer<stream::IStream>* stream, DbError* error) override {
    ++tls_starts;
    tls_host = str(e.host);
    framing = f;
    alpn = e.alpn ? e.alpn : "";
    if (e.tls_unique) CHECK(e.tls_unique->append(ConstByteView(reinterpret_cast<const uint8_t*>(unique.data()), unique.size())));
    if (tls_status != DbStatus::Ok) {
      (*stream)->close();
      if (error) error->set(tls_status, "the handshake failed");
    }
    return tls_status;   // (the pretend server does not mind that it stays in the clear)
  }
};

static ConnectionOptions options(TestAllocator& a, const char* database = "shop") {
  ConnectionOptions o(a);
  o.driver.assign("sqlserver");
  o.host.assign("db.test");
  o.user.assign("sa");
  o.password.assign("s3cr\xC3\xA9t");
  o.database.assign(database);
  return o;
}

// A connection to a pretend server, with everything that takes.
struct Bench {
  TestAllocator a;
  FakeSqlServer server;
  FakeTransport transport{a};
  SqlServerDriver driver{a};
  UniquePointer<IConnection> db;
  DbError error{a};
  UniquePointer<IResultSet> rows;
  Bench() { transport.servers["db.test:1433"] = &server; }
  ~Bench() {
    for (const std::string& c : server.complaints) printf("FAILED: the server complains: %s\n", c.c_str()), ++g_failed;
  }
  DbStatus connect(const ConnectionOptions& o) { return driver.connect(o, transport, &db, &error); }
  DbStatus connect() { return connect(options(a)); }
  DbStatus run(const char* sql) { return db->execute(sql, &rows); }
  std::string cell(uint64_t r, uint32_t c) { return rows ? str(rows->text(r, c)) : "(no rows)"; }
  std::string last_message() { return str(db->last_error().message.view()); }
};

// ------------------------------------------------------------------------------------------------------------------------------------------------------

static bool translated(TestAllocator& a, const char* sql, const char* expected, uint32_t markers, std::vector<DbParam> params = {}) {
  String out(a);
  uint32_t count = 99;
  const bool ok = translate_markers(sql, ArrayView<const DbParam>(params.data(), params.size()), &out, &count) && str(out.view()) == expected && count == markers;
  if (!ok) printf("   \"%s\" became \"%s\" with %u markers\n", sql, out.c_str(), count);
  return ok;
}

static void test_text() {
  TestAllocator a;
  {
    CHECK(translated(a, "SELECT * FROM t WHERE a = ? AND b=?", "SELECT * FROM t WHERE a = @P1 AND b=@P2", 2));
    CHECK(translated(a, "SELECT 'is it?', [what?], \"hm?\", ?", "SELECT 'is it?', [what?], \"hm?\", @P1", 1));
    CHECK(translated(a, "SELECT 'it''s ?', [a]]?], \"a\"\"?\", ?", "SELECT 'it''s ?', [a]]?], \"a\"\"?\", @P1", 1));
    CHECK(translated(a, "SELECT 1 -- why?\n, ?", "SELECT 1 -- why?\n, @P1", 1));
    CHECK(translated(a, "SELECT /* a /* nested ? */ ? */ ?", "SELECT /* a /* nested ? */ ? */ @P1", 1));
    CHECK(translated(a, "SELECT a ?? b, ?", "SELECT a ? b, @P1", 1));
    CHECK(translated(a, "x LIKE?AND y=?OR z=?1", "x LIKE @P1 AND y=@P2 OR z=@P3 1", 3));
    CHECK(translated(a, "f(?,?)", "f(@P1,NULL)", 2, {DbParam::from_int(1), DbParam::null()}));
    CHECK(translated(a, "a=?b", "a=NULL b", 1, {DbParam::null()}));
    CHECK(translated(a, "", "", 0) && translated(a, "?", "@P1", 1) && translated(a, "'open ?", "'open ?", 0) && translated(a, "[open ?", "[open ?", 0) && translated(a, "/* open ?", "/* open ?", 0));
    CHECK(translated(a, "a-?/?", "a-@P1/@P2", 2) && translated(a, "--?", "--?", 0) && translated(a, "/*/?*/?", "/*/?*/@P1", 1));

    const auto named = [&](const char* sql, const char* expected) {
      String s(a);
      const bool ok = append_statement_name(&s, sql) && str(s.view()) == expected;
      if (!ok) printf("   \"%s\" is called \"%s\"\n", sql, s.c_str());
      return ok;
    };
    CHECK(named("create table x (a int)", "CREATE TABLE") && named("  -- c\n /* d */ ;Set nocount on", "SET") && named("CREATE OR ALTER PROCEDURE p AS", "CREATE OR ALTER PROCEDURE"));
    CHECK(named("create unique  nonclustered\nindex i on t(a)", "CREATE UNIQUE NONCLUSTERED INDEX") && named("", "") && named("[x]", "") && named("123", "") && named("DROP", "DROP"));
    CHECK(named("(SELECT 1)", "SELECT") && named("begin transaction", "BEGIN TRANSACTION"));

    CHECK(valid_utf8("plain") && valid_utf8("\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80") && valid_utf8(""));
    for (const char* bad : {"\xC3", "\x80", "\xC0\x80", "\xE0\x80\x80", "\xED\xA0\x80", "\xF0\x80\x80\x80", "\xF4\x90\x80\x80", "\xF5\x80\x80\x80", "\xE2\x82", "\xE2\x28\xA1"}) CHECK(!valid_utf8(bad));

    // Collations: by language, by sort order, UTF-8.
    const auto page = [](const char* hex) {
      Collation c;
      const Bytes b = tds::hex(hex);
      memcpy(c.bytes, b.data(), 5);
      return code_page_of(c);
    };
    CHECK(page("0904D00034") == 1252 && page("0904D00000") == 1252 && page("1904D00000") == 1251 && page("1104D00000") == 932 && page("0408D00000") == 936 && page("0404D00000") == 950);
    CHECK(page("1204D00000") == 949 && page("0804D00000") == 1253 && page("1F04D00000") == 1254 && page("0D04D00000") == 1255 && page("0104D00000") == 1256 && page("2504D00000") == 1257);
    CHECK(page("2A04D00000") == 1258 && page("1E04D00000") == 874 && page("1504D00000") == 1250 && page("1A0CD00000") == 1251 && page("1A08D00000") == 1250 && page("1A04D00000") == 1250);
    CHECK(page("0904D0001E") == 437 && page("0904D00028") == 850 && page("0904D00051") == 1250 && page("0904D0006A") == 1251 && page("0904D01034") == 1252 && page("0904D02400") == 65001);

    const auto decoded = [&](uint32_t code_page, const char* hex, const char* expected) {
      String s(a);
      const Bytes b = tds::hex(hex);
      const bool ok = append_code_page_text(&s, code_page, ConstByteView(reinterpret_cast<const uint8_t*>(b.data()), b.size())) && str(s.view()) == expected;
      if (!ok) printf("   %u: \"%s\"\n", code_page, s.c_str());
      return ok;
    };
    CHECK(decoded(1252, "80 E9 41", "\xE2\x82\xAC\xC3\xA9" "A") && decoded(1251, "CF F0", "\xD0\x9F\xD1\x80") && decoded(932, "83 65 41", "\xE3\x83\x86" "A") && decoded(936, "D6 D0", "\xE4\xB8\xAD"));
    CHECK(decoded(949, "C7 D1", "\xED\x95\x9C") && decoded(950, "A4 A4", "\xE4\xB8\xAD") && decoded(65001, "E2 82 AC", "\xE2\x82\xAC") && decoded(437, "9B E1 F9", "\xC2\xA2\xC3\x9F\xE2\x88\x99"));
    CHECK(decoded(850, "D5 41", "\xC4\xB1" "A") && decoded(1250, "A3", "\xC5\x81") && decoded(1253, "E1", "\xCE\xB1") && decoded(1254, "FD", "\xC4\xB1") && decoded(874, "A1", "\xE0\xB8\x81"));
    CHECK(decoded(65001, "41 FF", "A\xEF\xBF\xBD") && decoded(1252, "", ""));
  }
  CHECK(a.live == 0);
}

static std::string shortest(TestAllocator& a, double v) {
  String s(a);
  CHECK(append_shortest(&s, __builtin_bit_cast(uint64_t, v), false));
  return str(s.view());
}
static std::string shortest_single(TestAllocator& a, float v) {
  String s(a);
  CHECK(append_shortest(&s, __builtin_bit_cast(uint32_t, v), true));
  return str(s.view());
}
// Only the digits, without zeros at either end.
static std::string digits_of(const std::string& text) {
  std::string d;
  for (char c : text.substr(0, text.find_first_of("eE")))
    if (c >= '0' && c <= '9') d += c;
  d.erase(0, d.find_first_not_of('0'));
  while (!d.empty() && d.back() == '0') d.pop_back();
  return d;
}

static void test_floats() {
  TestAllocator a;
  {
    CHECK(shortest(a, 0) == "0" && shortest(a, -0.0) == "0" && shortest(a, 1) == "1" && shortest(a, -1.5) == "-1.5" && shortest(a, 0.1) == "0.1" && shortest(a, 100) == "100");
    CHECK(shortest(a, 1e14) == "100000000000000" && shortest(a, 1e15) == "1E+15" && shortest(a, 1e25) == "1E+25" && shortest(a, 0.0001) == "0.0001" && shortest(a, 0.00001) == "1E-05");
    CHECK(shortest(a, 1234567.891) == "1234567.891" && shortest(a, 1.7976931348623157e308) == "1.7976931348623157E+308" && shortest(a, 5e-324) == "5E-324" && shortest(a, 0.3) == "0.3");
    CHECK(shortest_single(a, 0.1f) == "0.1" && shortest_single(a, 16777216) == "1.6777216E+07" && shortest_single(a, 3.4028235e38f) == "3.4028235E+38" && shortest_single(a, 1e-45f) == "1E-45");
    // Against the C++ library: the same digits, and the same number when read back.
    uint64_t seed = 88172645463325252ull;
    for (int i = 0; i < 60000; ++i) {
      seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17;
      const uint64_t bits = i % 4 == 0 ? seed & 0xFFF0000000000000ull : i % 4 == 1 ? (seed & 0x800FFFFFFFFFFFFFull) | (uint64_t(1000 + seed % 60) << 52) : seed;
      const double v = __builtin_bit_cast(double, bits);
      if (!isfinite(v)) continue;
      const std::string mine = shortest(a, v);
      char buffer[64];
      const std::string theirs(buffer, std::to_chars(buffer, buffer + 64, v, std::chars_format::scientific).ptr);
      if (strtod(mine.c_str(), nullptr) != v || digits_of(mine) != digits_of(theirs)) {
        printf("   %s, not %s\n", mine.c_str(), theirs.c_str());
        CHECK(false);
        break;
      }
      const float f = __builtin_bit_cast(float, uint32_t(seed >> 13));
      if (!isfinite(f)) continue;
      const std::string single = shortest_single(a, f);
      const std::string same(buffer, std::to_chars(buffer, buffer + 64, f, std::chars_format::scientific).ptr);
      if (strtof(single.c_str(), nullptr) != f || digits_of(single) != digits_of(same)) {
        printf("   %s, not %s\n", single.c_str(), same.c_str());
        CHECK(false);
        break;
      }
    }
  }
  CHECK(a.live == 0);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

static void test_login() {
  {
    Bench b;
    b.server.out.clear();
    ConnectionOptions o = options(b.a);
    o.application_name.assign("billing");
    CHECK(b.connect(o) == DbStatus::Ok && b.db && b.db->is_open() && !b.db->encrypted());
    CHECK(str(b.db->server_version()) == "16.0.1000" && b.db->dialect() == SqlDialect::SqlServer && b.db->can_cancel() && !strcmp(b.db->driver_name(), "sqlserver"));
    CHECK(b.server.login["user"] == "sa" && b.server.login["password"] == "s3cr\xC3\xA9t" && b.server.login["database"] == "shop" && b.server.login["program"] == "billing");
    CHECK(b.server.login["server"] == "db.test" && b.server.login["host"] == "TheoryCraftOS" && b.server.login["library"] == "TheoryCraftOS" && b.server.login["language"].empty());
    CHECK(b.server.wanted_version == 0x74000004 && b.server.wanted_packet == 8000 && b.server.asked_utf8 && b.server.asked_encryption == 2 && b.server.instance.empty());
    // 's' is 0x73: 0x37 ^ 0xA5; a zero byte is 0xA5.
    CHECK(b.server.password_raw.substr(0, 4) == tds::hex("92 A5 96 A5"));
    CHECK(b.server.login_raw.substr(24, 4) == tds::hex("E0 03 00 18"));
    CHECK(b.db->messages().empty() && b.db->last_error().status == DbStatus::Ok && !b.db->in_transaction());
    CHECK(b.db->ping() == DbStatus::Ok);
    b.db->close();
    b.db->close();
    CHECK(!b.db->is_open() && b.db->ping() == DbStatus::Closed && b.db->last_error().status == DbStatus::Closed);
    CHECK(b.db->use_database("x") == DbStatus::Closed);
  }
  {   // through the manager, by both names
    Bench b;
    DatabaseManager manager(b.a, &b.transport);
    manager.add_driver(&b.driver);
    CHECK(manager.connect("mssql://sa:s3cr%C3%A9t@db.test/shop", &b.db, &b.error) == DbStatus::Ok);
    CHECK(manager.connect("sqlserver://sa:s3cr%C3%A9t@db.test", &b.db, &b.error) == DbStatus::Ok && b.server.login["database"].empty());
    CHECK(b.driver.default_port() == 1433 && !strcmp(b.driver.login_fields().usual_user, "sa") && b.driver.login_fields().user_required && !strcmp(b.driver.display_name(), "SQL Server"));
    CHECK(b.driver.handles_scheme("sqlserver") && b.driver.handles_scheme("mssql") && !b.driver.handles_scheme("mysql"));
  }
  {   // wrong password, no such database, a server that gives no login
    Bench b;
    ConnectionOptions o = options(b.a);
    o.password.assign("nope");
    CHECK(b.connect(o) == DbStatus::AuthFailed && !b.db && b.error.status == DbStatus::AuthFailed && str(b.error.message.view()) == "Login failed for user 'sa'." && str(b.error.sqlstate.view()) == "28000");
    b.server.login_error = tds::error(4060, "Cannot open database \"shop\" requested by the login. The login failed.", 11) + tds::error(18456, "Login failed for user 'sa'.", 14) + tds::done(tds::kFailed);
    CHECK(b.connect() == DbStatus::Server && str(b.error.message.view()).find("Cannot open database") == 0 && str(b.error.detail.view()) == "Msg 4060, Level 11, State 1, Line 1");
    b.server.login_error = tds::done();
    CHECK(b.connect() == DbStatus::Protocol && !b.db);
    b.server.login_error = tds::hex("ED 0200 0000") + tds::done();
    CHECK(b.connect() == DbStatus::Protocol);   // (a Windows login that nobody started)
    b.server.login_error.clear();
    b.server.protocol = 0x71000001;
    CHECK(b.connect() == DbStatus::NotSupported);
    b.server.protocol = 0x730B0003;   // 2008 R2
    b.server.major = 10;
    CHECK(b.connect() == DbStatus::Ok);
    b.server.silent = true;
    b.db.reset();
    CHECK(b.connect() == DbStatus::Timeout && !b.db);
  }
  {   // options that cannot work
    Bench b;
    ConnectionOptions o = options(b.a);
    o.user.clear();
    CHECK(b.connect(o) == DbStatus::InvalidArgument);
    o = options(b.a);
    o.host.clear();
    CHECK(b.connect(o) == DbStatus::InvalidArgument);
    o = options(b.a);
    o.password.assign(std::string(129, 'x').c_str());
    CHECK(b.connect(o) == DbStatus::InvalidArgument && b.server.logins == 0);
    o = options(b.a);
    o.password.assign("\xC3");
    CHECK(b.connect(o) == DbStatus::InvalidArgument && b.server.logins == 0);
    o = options(b.a);
    o.host.assign("db.test\\SQLEXPRESS");
    const int before = b.server.prelogins;
    CHECK(b.connect(o) == DbStatus::NotSupported && b.server.prelogins == before);   // (this transport has no datagrams)
    o.port = 1433;
    CHECK(b.connect(o) == DbStatus::Ok && b.server.instance == "SQLEXPRESS" && b.transport.opened.back() == "db.test:1433" && b.server.login["server"] == "db.test");
    o = options(b.a);
    o.host.assign("elsewhere");
    CHECK(b.connect(o) == DbStatus::ConnectFailed && str(b.error.message.view()) == "nobody there");
  }
  {   // the packet size that the server names is used from then on
    Bench b;
    b.server.packet_size = 512;
    CHECK(b.connect() == DbStatus::Ok);
    b.server.largest_packet = 0;
    const std::string sql = "SELECT '" + std::string(3000, 'x') + "'";
    CHECK(b.db->execute(StringView(sql.data(), sql.size())) == DbStatus::Ok && b.server.sql_log.back() == sql && b.server.largest_packet == 512);
    b.server.packet_size = 100;
    b.db.reset();
    CHECK(b.connect() == DbStatus::Protocol);
  }
}

static void test_encryption() {
  struct Case {
    TlsMode mode;
    bool available;       // TLS on this side
    uint8_t answer;       // the server's
    uint8_t asked;        // what it should have been asked
    DbStatus status;
    bool encrypted;
  };
  const uint8_t nothing = 0xFF;
  const Case cases[] = {
      {TlsMode::Disable, true, 2, 2, DbStatus::Ok, false},       {TlsMode::Disable, true, 3, 2, DbStatus::TlsFailed, false},           {TlsMode::Disable, true, 0, 2, DbStatus::Ok, false},
      {TlsMode::Prefer, true, 1, 1, DbStatus::Ok, true},         {TlsMode::Prefer, true, 3, 1, DbStatus::Ok, true},                    {TlsMode::Prefer, true, 2, 1, DbStatus::Ok, false},
      {TlsMode::Prefer, false, 2, 2, DbStatus::Ok, false},       {TlsMode::Prefer, false, 3, 2, DbStatus::TlsFailed, false},           {TlsMode::Require, true, 1, 1, DbStatus::Ok, true},
      {TlsMode::Require, true, 2, 1, DbStatus::TlsFailed, false}, {TlsMode::Require, true, 0, 1, DbStatus::TlsFailed, false},          {TlsMode::Require, false, 1, nothing, DbStatus::TlsFailed, false},
      {TlsMode::RequireUnverified, true, 3, 1, DbStatus::Ok, true}, {TlsMode::RequireUnverified, true, 2, 1, DbStatus::TlsFailed, false}, {TlsMode::Prefer, true, 9, 1, DbStatus::Protocol, false},
  };
  for (const Case& c : cases) {
    Bench b;
    b.transport.tls = c.available;
    b.server.encryption = c.answer;
    ConnectionOptions o = options(b.a);
    o.tls = c.mode;
    const DbStatus status = b.connect(o);
    const bool ok = status == c.status && b.server.asked_encryption == c.asked && (c.status != DbStatus::Ok || b.db->encrypted() == c.encrypted) && b.transport.tls_starts == (c.encrypted ? 1 : 0) &&
                    (c.status == DbStatus::Ok || (b.server.logins == 0 && b.error.status == c.status && !b.error.message.empty()));
    if (!ok) printf("   mode %d, available %d, answer %d: %s, asked %d\n", int(c.mode), c.available, c.answer, db_status_name(status), b.server.asked_encryption);
    CHECK(ok);
    if (c.encrypted) CHECK(b.transport.framing == TlsFraming::TdsPrelogin && b.transport.tls_host == "db.test");
  }
  Bench b;
  b.transport.tls = true;
  b.server.encryption = 1;
  b.transport.tls_status = DbStatus::TlsFailed;
  CHECK(b.connect() == DbStatus::TlsFailed && b.server.logins == 0 && str(b.error.message.view()) == "the handshake failed");
}

static void test_strict() {
  Bench b;
  b.transport.tls = true;
  b.server.encryption = 0;   // (whatever it says)
  b.server.protocol = 0x08000000;
  ConnectionOptions o = options(b.a);
  o.tls = TlsMode::Strict;
  CHECK(b.connect(o) == DbStatus::Ok && b.db->encrypted() && b.transport.tls_starts == 1 && b.transport.framing == TlsFraming::None && b.transport.alpn == "tds/8.0" && b.server.wanted_version == 0x08000000);
  CHECK(b.db->ping() == DbStatus::Ok);
  b.db.reset();
  const int before = b.server.prelogins;
  b.transport.tls_status = DbStatus::TlsFailed;
  CHECK(b.connect(o) == DbStatus::TlsFailed && b.server.prelogins == before && str(b.error.message.view()) == "the handshake failed" && str(b.error.detail.view()).find("SQL Server 2022") != std::string::npos);
  b.transport.tls = false;
  CHECK(b.connect(o) == DbStatus::TlsFailed && b.server.prelogins == before);
  ConnectionOptions with_instance(b.a), broken(b.a);
  CHECK(parse_database_url("sqlserver://sa@db.test%5CSALES/shop", &with_instance) && str(with_instance.host.view()) == "db.test\\SALES" && with_instance.port == 0);
  CHECK(!parse_database_url("sqlserver://sa@db%5/shop", &broken));
  ConnectionOptions url(b.a);
  CHECK(parse_database_url("sqlserver://h?sslmode=strict&login=windows", &url) && url.tls == TlsMode::Strict && url.login == LoginKind::Windows && !parse_database_url("sqlserver://h?login=maybe", &url));
}

static std::string directory_answer(const std::string& text) { return tds::u8(5) + tds::u16(uint32_t(text.size())) + text; }

static void test_instances() {
  const std::string sales = "ServerName;DB;InstanceName;SALES;IsClustered;No;Version;16.0.1000.6;np;\\\\DB\\pipe\\MSSQL$SALES\\sql\\query;tcp;49731;;";
  {
    Bench b;
    b.transport.servers["db.test:49731"] = &b.server;
    b.transport.directory = directory_answer(sales);
    b.transport.lost = 2;
    b.server.instance_answer = 0;
    ConnectionOptions o = options(b.a);
    o.host.assign("db.test\\Sales");
    CHECK(b.connect(o) == DbStatus::Ok && b.server.instance == "Sales" && b.transport.opened == std::vector<std::string>({"db.test:49731"}));
    CHECK(b.transport.asked.size() == 3 && b.transport.asked[0] == std::string("db.test:1434 \x04Sales\0", 20));
    b.transport.lost = 3;
    CHECK(b.connect(o) == DbStatus::ConnectFailed && b.transport.asked.size() == 6 && str(b.error.message.view()).find("SQL Server Browser") != std::string::npos);
    b.transport.lost = 0;
    b.server.instance_answer = 1;   // somebody else has the port now
    CHECK(b.connect(o) == DbStatus::ConnectFailed && str(b.error.message.view()).find("another instance") == 0);
    b.server.instance_answer = 0;
    // The one without a name goes by a name too, and a port that is given needs nobody to be asked.
    const size_t asked = b.transport.asked.size();
    o.host.assign("db.test\\mssqlserver");
    CHECK(b.connect(o) == DbStatus::Ok && b.server.instance.empty() && b.transport.opened.back() == "db.test:1433");
    o.host.assign("db.test\\Sales");
    o.port = 1433;
    CHECK(b.connect(o) == DbStatus::Ok && b.transport.opened.back() == "db.test:1433" && b.transport.asked.size() == asked);
    o.port = 0;
    o.host.assign(("db.test\\" + std::string(33, 'x')).c_str());
    CHECK(b.connect(o) == DbStatus::InvalidArgument);
  }
  const struct {
    std::string answer;
    DbStatus status;
  } cases[] = {
      {directory_answer("ServerName;DB;InstanceName;SALES;IsClustered;No;Version;16.0;np;x;;"), DbStatus::ConnectFailed},
      {directory_answer("ServerName;DB;InstanceName;OTHER;tcp;1433;;"), DbStatus::Protocol},
      {directory_answer("InstanceName;SALES;tcp;70000;;"), DbStatus::Protocol},
      {directory_answer("InstanceName;SALES;tcp;x;;"), DbStatus::Protocol},
      {directory_answer("InstanceName;SALES;;tcp;1433;;"), DbStatus::ConnectFailed},   // (of another instance)
      {directory_answer(""), DbStatus::Protocol},
      {"\x05", DbStatus::Protocol},
      {"\x06" + directory_answer(sales).substr(1), DbStatus::Protocol},
      {directory_answer(sales).substr(0, 40), DbStatus::Protocol},
      {directory_answer("InstanceName;SALES;tcp;1433"), DbStatus::Ok},
  };
  for (const auto& c : cases) {
    Bench b;
    b.transport.directory = c.answer;
    ConnectionOptions o = options(b.a);
    o.host.assign("db.test\\SALES");
    const DbStatus status = b.connect(o);
    if (status != c.status) printf("   \"%s\": %s\n", c.answer.c_str(), db_status_name(status));
    CHECK(status == c.status);
  }
  Bench b;
  ConnectionOptions o = options(b.a);
  o.host.assign("db.test\\SALES");
  o.connect_timeout_ms = 1;
  const std::string good = directory_answer(sales);
  for (size_t i = 0; i < good.size(); ++i)
    for (int bit = 0; bit < 8; bit += 3) {
      b.transport.directory = good;
      b.transport.directory[i] ^= char(1 << bit);
      (void)b.connect(o);
    }
}

static uint64_t domain_clock(void*) { return (1700000000ull + 11644473600ull) * 10000000ull; }

// A domain, a SQL Server in it, and the driver with what Windows logins need.
struct WindowsBench {
  TestAllocator a;
  krb_test::TestDomain domain;
  krb_test::TestAcceptor acceptor;
  krb_test::ScriptRandom random;
  FakeWindowsLogin login;
  FakeSqlServer server;
  FakeTransport transport{a};
  SqlServerDriver driver{a, sqlserver::WindowsServices{&random, &domain.transport, domain_clock, nullptr}};
  UniquePointer<IConnection> db;
  DbError error{a};
  ConnectionOptions o{a};
  explicit WindowsBench(const char* service = "MSSQLSvc/db.corp.example.com:1433") {
    acceptor.service_key = krb_test::make_key(18, domain.kdc.random);
    if (*service) domain.kdc.services[service] = acceptor.service_key;
    login.kerberos = &acceptor;
    server.windows = [this](const Bytes& token, Bytes* reply, bool* accepted) {
      const FakeWindowsLogin::Ends e = login.take(token, reply);
      *accepted = e == FakeWindowsLogin::Ends::Accepted;
      return e == FakeWindowsLogin::Ends::Goes;
    };
    for (const char* host : {"db.corp.example.com", "db", "10.0.0.2"}) transport.servers[std::string(host) + ":1433"] = &server;
    o.driver.assign("sqlserver");
    o.host.assign("db.corp.example.com");
    o.user.assign("CORP\\alice");
    o.password.assign("S3cret!");
  }
  ~WindowsBench() {
    for (const std::string& c : server.complaints) printf("FAILED: the server complains: %s\n", c.c_str()), ++g_failed;
  }
  DbStatus connect() {
    const DbStatus status = driver.connect(o, transport, &db, &error);
    if (!login.why.empty()) printf("   (the server: %s)\n", login.why.c_str());
    return status;
  }
  std::string said() { return str(error.message.view()); }
};

static void test_windows_login() {
  {   // Kerberos: the first token is the only one, and the proof comes with the end of the login
    WindowsBench b;
    CHECK(b.connect() == DbStatus::Ok && b.login.used_kerberos && b.login.tokens == 1 && b.server.sspi_messages == 0 && b.acceptor.client == "alice" && b.domain.kdc.last_service == "MSSQLSvc/db.corp.example.com:1433");
    CHECK(b.db && b.db->ping() == DbStatus::Ok && b.server.login_raw.find(tds::wide("S3cret!")) == std::string::npos);
  }
  for (const char* user : {"alice@corp.example.com", "corp.example.com\\alice", "alice"}) {   // the other ways to write it; the last needs to be told
    WindowsBench b;
    b.o.user.assign(user);
    b.o.login = LoginKind::Windows;
    CHECK(b.connect() == DbStatus::Ok && b.login.used_kerberos);
  }
  {   // signatures of the list of mechanisms, when they are asked for or sent
    WindowsBench b;
    b.login.request_mic = true;
    CHECK(b.connect() == DbStatus::Ok && b.login.client_mic && b.server.sspi_messages == 1);
    WindowsBench c;
    c.login.server_mic = true;
    CHECK(c.connect() == DbStatus::Ok && c.login.client_mic);
    WindowsBench d;
    d.login.server_mic = d.login.damage_mic = true;
    CHECK(d.connect() == DbStatus::AuthFailed && !d.db && d.said() == "the server could not prove that it is the right one");
  }
  {   // a short name, and a service that is registered without its port
    WindowsBench b;
    b.o.host.assign("db");
    b.o.user.assign("alice@corp.example.com");
    b.o.login = LoginKind::Windows;
    CHECK(b.connect() == DbStatus::Ok && b.login.used_kerberos && b.domain.kdc.last_service == "MSSQLSvc/db.corp.example.com:1433");
    WindowsBench c("MSSQLSvc/db.corp.example.com");
    CHECK(c.connect() == DbStatus::Ok && c.login.used_kerberos && c.domain.kdc.last_service == "MSSQLSvc/db.corp.example.com");
  }
  {   // the domain refuses: the server is not even asked
    WindowsBench b;
    b.o.password.assign("wrong");
    CHECK(b.connect() == DbStatus::AuthFailed && b.server.logins == 0 && b.said() == "the Windows domain refused the password");
    b.o.user.assign("CORP\\nobody");
    CHECK(b.connect() == DbStatus::AuthFailed && b.server.logins == 0 && b.said() == "the Windows domain does not know this user");
    b.o.user.assign("CORP\\");
    CHECK(b.connect() == DbStatus::InvalidArgument);
  }
  {   // the server cannot use the ticket
    WindowsBench b;
    b.acceptor.error_code = 41;
    CHECK(b.connect() == DbStatus::AuthFailed && b.said().find("service principal name") != std::string::npos);
  }
  {   // NTLM: no service known to the domain, no KDC, an address, an account of the server's machine
    WindowsBench b("");
    CHECK(b.connect() == DbStatus::Ok && !b.login.used_kerberos && !b.login.used_spnego && b.login.tokens == 2 && b.server.sspi_messages == 1);
    WindowsBench c;
    c.domain.transport.kdcs.clear();
    CHECK(c.connect() == DbStatus::Ok && !c.login.used_kerberos);
    WindowsBench d;
    d.o.host.assign("10.0.0.2");
    d.login.service = "MSSQLSvc/10.0.0.2:1433";
    CHECK(d.connect() == DbStatus::Ok && !d.login.used_kerberos && d.domain.transport.log.empty());
    WindowsBench e;
    e.o.user.assign("DB\\alice");
    e.login.domain = "DB";
    CHECK(e.connect() == DbStatus::Ok && !e.login.used_kerberos && e.domain.transport.log.empty());
    WindowsBench f("");
    f.login.no_time = true;   // an old server
    CHECK(f.connect() == DbStatus::Ok);
    WindowsBench g("");
    g.login.password = "another";
    CHECK(g.connect() == DbStatus::AuthFailed && !g.db && g.said().find("Login failed. The login is from an untrusted domain") == 0 && g.login.why == "the password");
  }
  {   // NTLM inside SPNEGO, when the server would have that
    WindowsBench b;
    b.login.pick_ntlm = true;
    CHECK(b.connect() == DbStatus::Ok && b.login.used_spnego && !b.login.used_kerberos && b.login.client_mic && b.server.sspi_messages == 2);
    WindowsBench c;
    c.login.pick_ntlm = c.login.damage_mic = true;
    CHECK(c.connect() == DbStatus::AuthFailed && !c.db && c.said() == "the server's part of the Windows login is not genuine");
  }
  for (const bool kerberos : {true, false}) {   // both are tied to the TLS connection
    WindowsBench b(kerberos ? "MSSQLSvc/db.corp.example.com:1433" : "");
    b.transport.tls = true;
    b.transport.unique = "finished-12b";
    b.server.encryption = 1;
    b.login.tls_unique.assign(b.transport.unique.begin(), b.transport.unique.end());
    CHECK(b.connect() == DbStatus::Ok && b.login.used_kerberos == kerberos);
  }
  {   // what the driver offers; without random numbers there are no such logins
    TestAllocator a;
    WindowsBench b;
    CHECK(b.driver.login_fields().windows_login && b.driver.login_fields().tls_strict && !SqlServerDriver(a).login_fields().windows_login);
    Bench plain;
    ConnectionOptions o = options(plain.a);
    o.user.assign("CORP\\alice");
    CHECK(plain.connect(o) == DbStatus::NotSupported && plain.server.logins == 0);
  }
  // Damaged and cut tokens of the server, in all three kinds of login.
  for (int kind = 0; kind < 3; ++kind)
    for (int damaged = 0; damaged < 2; ++damaged)
      for (size_t at = 0; at < 400; at += 3) {
        WindowsBench b(kind == 1 ? "" : "MSSQLSvc/db.corp.example.com:1433");
        b.login.pick_ntlm = kind == 2;
        int number = 0;
        bool reached = false;
        b.server.windows = [&](const Bytes& token, Bytes* reply, bool* accepted) {
          const FakeWindowsLogin::Ends e = b.login.take(token, reply);
          if (number++ == damaged && at < reply->size()) {
            reached = true;
            if (at % 2) reply->resize(at);
            else (*reply)[at] ^= char(1 << (at % 7));
          }
          *accepted = e == FakeWindowsLogin::Ends::Accepted;
          return e == FakeWindowsLogin::Ends::Goes;
        };
        (void)b.driver.connect(b.o, b.transport, &b.db, &b.error);
        b.server.complaints.clear();
        if (!reached) break;
      }
}

static void test_routing() {
  {
    Bench b;
    FakeSqlServer second, third;
    b.server.route_host = "worker.test";
    b.server.route_port = 11000;
    second.route_host = "last.test\\instance";
    second.route_port = 11001;
    b.transport.servers["worker.test:11000"] = &second;
    b.transport.servers["last.test:11001"] = &third;
    b.transport.tls = true;
    b.server.encryption = second.encryption = third.encryption = 1;
    CHECK(b.connect() == DbStatus::Ok && b.db->is_open() && b.db->encrypted() && b.transport.tls_starts == 3 && b.transport.tls_host == "last.test");
    CHECK(b.transport.opened == std::vector<std::string>({"db.test:1433", "worker.test:11000", "last.test:11001"}));
    CHECK(third.login["server"] == "last.test" && third.login["database"] == "shop" && third.complaints.empty() && second.complaints.empty());
    b.db.reset();
  }
  Bench b;   // round and round
  b.server.route_host = "db.test";
  b.server.route_port = 1433;
  CHECK(b.connect() == DbStatus::ConnectFailed && b.server.logins == 11 && !b.db);
  b.server.route_port = 0;
  CHECK(b.connect() == DbStatus::Protocol);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

// One column of one type: a value as it is sent and the text it should become ("\1" for NULL).
struct TypeCase {
  const char* what;
  Bytes type, value;
  std::string text;
  DbType kind;
};

static std::vector<TypeCase> type_cases() {
  using namespace tds;
  const Bytes latin = kLatin1, utf8 = hex("0904D02400"), russian = hex("1904D00000");
  const Bytes pointer = u8(16) + Bytes(16, 'p') + Bytes(8, 't');
  const Bytes guid = hex("FF19966F868B11D0B42D00C04FC964FF");
  std::string big;
  for (int i = 0; i < 5000; ++i) big += char('a' + i % 26);
  return {
      // never NULL
      {"tinyint", hex("30"), hex("FF"), "255", DbType::Integer},
      {"smallint", hex("34"), hex("0080"), "-32768", DbType::Integer},
      {"int", hex("38"), hex("D6FFFFFF"), "-42", DbType::Integer},
      {"bigint", hex("7F"), hex("0000000000000080"), "-9223372036854775808", DbType::Integer},
      {"bit", hex("32"), hex("01"), "1", DbType::Boolean},
      {"real", hex("3B"), hex("CDCCCC3D"), "0.1", DbType::Real},
      {"float", hex("3E"), hex("000000000000F8BF"), "-1.5", DbType::Real},
      {"money", hex("3C"), hex("00000000 E0930400"), "30.0000", DbType::Decimal},
      {"money, negative", hex("3C"), hex("FFFFFFFF FFFFFFFF"), "-0.0001", DbType::Decimal},
      {"money, least", hex("3C"), hex("00000080 00000000"), "-922337203685477.5808", DbType::Decimal},
      {"smallmoney", hex("7A"), hex("FFFFFF7F"), "214748.3647", DbType::Decimal},
      {"datetime", hex("3D"), hex("00000000 00000000"), "1900-01-01 00:00:00.000", DbType::Timestamp},
      {"datetime, last", hex("3D"), hex("7F242D00 FF818B01"), "9999-12-31 23:59:59.997", DbType::Timestamp},
      {"datetime, first", hex("3D"), hex("462EFFFF 01000000"), "1753-01-01 00:00:00.003", DbType::Timestamp},
      {"smalldatetime", hex("3A"), hex("FFFF 9F05"), "2079-06-06 23:59:00", DbType::Timestamp},
      {"null", hex("1F"), "", kNull, DbType::Unknown},
      // the same, perhaps NULL
      {"intn 1", hex("2601"), hex("01 07"), "7", DbType::Integer},
      {"intn 2", hex("2602"), hex("02 FFFF"), "-1", DbType::Integer},
      {"intn 4", hex("2604"), hex("04 FFFFFF7F"), "2147483647", DbType::Integer},
      {"intn 8", hex("2608"), hex("08 FFFFFFFFFFFFFF7F"), "9223372036854775807", DbType::Integer},
      {"intn null", hex("2604"), hex("00"), kNull, DbType::Integer},
      {"bitn", hex("6801"), hex("01 00"), "0", DbType::Boolean},
      {"bitn null", hex("6801"), hex("00"), kNull, DbType::Boolean},
      {"floatn 4", hex("6D04"), hex("04 0000C03F"), "1.5", DbType::Real},
      {"floatn 8", hex("6D08"), hex("08 9A9999999999B93F"), "0.1", DbType::Real},
      {"moneyn 8", hex("6E08"), hex("08 01000000 00000000"), "429496.7296", DbType::Decimal},
      {"moneyn 4", hex("6E04"), hex("04 10270000"), "1.0000", DbType::Decimal},
      {"datetimen 8", hex("6F08"), hex("08 22B00000 02000000"), "2023-06-15 00:00:00.007", DbType::Timestamp},
      {"datetimen 4", hex("6F04"), hex("04 0000 0100"), "1900-01-01 00:01:00", DbType::Timestamp},
      {"datetimen null", hex("6F08"), hex("00"), kNull, DbType::Timestamp},
      {"uniqueidentifier", hex("2410"), u8(16) + guid, "6F9619FF-8B86-D011-B42D-00C04FC964FF", DbType::Uuid},
      {"uniqueidentifier null", hex("2410"), hex("00"), kNull, DbType::Uuid},
      // decimal
      {"decimal 5", hex("6A 05 05 02"), hex("05 01 39300000"), "123.45", DbType::Decimal},
      {"decimal small", hex("6A 05 05 04"), hex("05 00 05000000"), "-0.0005", DbType::Decimal},
      {"decimal zero", hex("6A 05 05 02"), hex("05 00 00000000"), "0.00", DbType::Decimal},
      {"numeric 9", hex("6C 09 13 00"), hex("09 01 FFFFFFFFFFFFFFFF"), "18446744073709551615", DbType::Decimal},
      {"numeric 13", hex("6C 0D 1C 01"), hex("0D 01 000000000000000001000000"), "1844674407370955161.6", DbType::Decimal},
      {"decimal 38", hex("6A 11 26 00"), hex("11 00 FFFFFFFF3F228A097AC4865AA84C3B4B"), "-99999999999999999999999999999999999999", DbType::Decimal},
      {"decimal 38,38", hex("6A 11 26 26"), hex("11 01 01000000000000000000000000000000"), "0.00000000000000000000000000000000000001", DbType::Decimal},
      {"decimal null", hex("6A 11 26 0A"), hex("00"), kNull, DbType::Decimal},
      {"old decimal", hex("37 05 05 01"), hex("05 01 0A000000"), "1.0", DbType::Decimal},
      {"old numeric", hex("3F 05 05 01"), hex("05 00 0B000000"), "-1.1", DbType::Decimal},
      // dates and times
      {"date", hex("28"), hex("03 000000"), "0001-01-01", DbType::Date},
      {"date, last", hex("28"), hex("03 DAB937"), "9999-12-31", DbType::Date},
      {"date null", hex("28"), hex("00"), kNull, DbType::Date},
      {"time 7", hex("29 07"), hex("05 FFBF692AC9"), "23:59:59.9999999", DbType::Time},
      {"time 0", hex("29 00"), hex("03 7F5101"), "23:59:59", DbType::Time},
      {"time 3", hex("29 03"), hex("04 01000000"), "00:00:00.001", DbType::Time},
      {"time null", hex("29 07"), hex("00"), kNull, DbType::Time},
      {"datetime2 7", hex("2A 07"), hex("08 0100000000 DAB937"), "9999-12-31 00:00:00.0000001", DbType::Timestamp},
      {"datetime2 0", hex("2A 00"), hex("06 100E00 1F0100"), "0001-10-15 01:00:00", DbType::Timestamp},
      {"datetimeoffset 0", hex("2B 00"), hex("08 80510100 0000 0000").substr(0, 1) + hex("7F5101 000000 7800"), "0001-01-02 01:59:59 +02:00", DbType::Timestamp},
      {"datetimeoffset back", hex("2B 00"), hex("08 000000 010000 A6FE"), "0001-01-01 18:14:00 -05:46", DbType::Timestamp},
      {"datetimeoffset null", hex("2B 07"), hex("00"), kNull, DbType::Timestamp},
      // text
      {"varchar", u8(0xA7) + u16(20) + latin, u16(5) + "caf\xE9\x80", "caf\xC3\xA9\xE2\x82\xAC", DbType::Text},
      {"varchar, Russian", u8(0xA7) + u16(20) + russian, u16(2) + "\xCF\xF0", "\xD0\x9F\xD1\x80", DbType::Text},
      {"varchar, UTF-8", u8(0xA7) + u16(20) + utf8, u16(4) + "\xF0\x9F\x98\x80", "\xF0\x9F\x98\x80", DbType::Text},
      {"varchar, empty", u8(0xA7) + u16(20) + latin, u16(0), "", DbType::Text},
      {"varchar null", u8(0xA7) + u16(20) + latin, u16(0xFFFF), kNull, DbType::Text},
      {"char", u8(0xAF) + u16(4) + latin, u16(4) + "ab  ", "ab  ", DbType::Text},
      {"nvarchar", nvarchar_type(40), nvarchar("z\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80"), "z\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80", DbType::Text},
      {"nvarchar, half a pair", nvarchar_type(40), u16(4) + hex("3DD8 4100"), "\xEF\xBF\xBD" "A", DbType::Text},
      {"nchar", u8(0xEF) + u16(4) + latin, nvarchar("a "), "a ", DbType::Text},
      {"old varchar", hex("27 10"), u8(3) + "abc", "abc", DbType::Text},
      {"old char", hex("2F 10"), hex("00"), kNull, DbType::Text},
      {"varchar(max)", u8(0xA7) + u16(0xFFFF) + latin, chunks(big, 1000, true), big, DbType::Text},
      {"varchar(max), UTF-8 cut in a character", u8(0xA7) + u16(0xFFFF) + utf8, chunks("\xE2\x82\xAC\xE2\x82\xAC", 4, false), "\xE2\x82\xAC\xE2\x82\xAC", DbType::Text},
      {"nvarchar(max)", nvarchar_type(0xFFFF), chunks(wide(big), 777, false), big, DbType::Text},
      {"nvarchar(max), empty", nvarchar_type(0xFFFF), chunks("", 1, true), "", DbType::Text},
      {"nvarchar(max) null", nvarchar_type(0xFFFF), u64(~uint64_t{0}), kNull, DbType::Text},
      {"text", u8(0x23) + u32(0x7FFFFFFF) + latin, pointer + u32(3) + "d\xE9" "f", "d\xC3\xA9" "f", DbType::Text},
      {"text null", u8(0x23) + u32(0x7FFFFFFF) + latin, u8(0), kNull, DbType::Text},
      {"ntext", u8(0x63) + u32(0x7FFFFFFE) + latin, pointer + u32(4) + wide("\xC3\xA9!"), "\xC3\xA9!", DbType::Text},
      {"xml", hex("F1 00"), chunks(hex("FFFE") + wide("<a/>"), 3, false), "<a/>", DbType::Text},
      {"xml with a schema", hex("F1 01") + b_varchar("shop") + b_varchar("dbo") + us_varchar("Orders"), chunks(wide("<b/>"), 100, true), "<b/>", DbType::Text},
      // bytes
      {"varbinary", hex("A5 1000"), u16(3) + hex("00ABFF"), "\\x00abff", DbType::Bytes},
      {"varbinary, empty", hex("A5 1000"), u16(0), "\\x", DbType::Bytes},
      {"varbinary null", hex("A5 1000"), u16(0xFFFF), kNull, DbType::Bytes},
      {"binary", hex("AD 0200"), u16(2) + hex("0102"), "\\x0102", DbType::Bytes},
      {"old varbinary", hex("25 10"), u8(1) + hex("7F"), "\\x7f", DbType::Bytes},
      {"old binary", hex("2D 10"), u8(1) + hex("7F"), "\\x7f", DbType::Bytes},
      {"varbinary(max)", hex("A5 FFFF"), chunks(hex("0102030405"), 2, true), "\\x0102030405", DbType::Bytes},
      {"image", hex("22 FFFFFF7F"), pointer + u32(2) + hex("CAFE"), "\\xcafe", DbType::Bytes},
      {"hierarchyid", hex("F0 7C03") + b_varchar("shop") + b_varchar("sys") + b_varchar("hierarchyid") + us_varchar("Microsoft.SqlServer.Types.SqlHierarchyId"), chunks(hex("58"), 9, true), "\\x58", DbType::Bytes},
      {"geography null", hex("F0 FFFF") + b_varchar("shop") + b_varchar("sys") + b_varchar("geography") + us_varchar("x"), u64(~uint64_t{0}), kNull, DbType::Bytes},
      // sql_variant
      {"variant null", hex("62 491F0000"), u32(0), kNull, DbType::Unknown},
      {"variant int", hex("62 491F0000"), u32(6) + hex("38 00 2A000000"), "42", DbType::Unknown},
      {"variant tinyint", hex("62 491F0000"), u32(3) + hex("30 00 C8"), "200", DbType::Unknown},
      {"variant bit", hex("62 491F0000"), u32(3) + hex("32 00 01"), "1", DbType::Unknown},
      {"variant float", hex("62 491F0000"), u32(10) + hex("3E 00 000000000000F03F"), "1", DbType::Unknown},
      {"variant money", hex("62 491F0000"), u32(10) + hex("3C 00 00000000 01000000"), "0.0001", DbType::Unknown},
      {"variant datetime", hex("62 491F0000"), u32(10) + hex("3D 00 00000000 00000000"), "1900-01-01 00:00:00.000", DbType::Unknown},
      {"variant date", hex("62 491F0000"), u32(5) + hex("28 00 000000"), "0001-01-01", DbType::Unknown},
      {"variant time", hex("62 491F0000"), u32(6) + hex("29 01 00 010000"), "00:00:01", DbType::Unknown},
      {"variant datetimeoffset", hex("62 491F0000"), u32(11) + hex("2B 01 00 010000 010000 0000"), "0001-01-02 00:00:01 +00:00", DbType::Unknown},
      {"variant decimal", hex("62 491F0000"), u32(9) + hex("6C 02 05 02 01 39300000"), "123.45", DbType::Unknown},
      {"variant guid", hex("62 491F0000"), u32(18) + hex("24 00") + guid, "6F9619FF-8B86-D011-B42D-00C04FC964FF", DbType::Unknown},
      {"variant varchar", hex("62 491F0000"), u32(10) + hex("A7 07") + latin + u16(10) + "\xE9", "\xC3\xA9", DbType::Unknown},
      {"variant nvarchar", hex("62 491F0000"), u32(13) + hex("E7 07") + latin + u16(10) + wide("\xC3\xA9!"), "\xC3\xA9!", DbType::Unknown},
      {"variant varbinary", hex("62 491F0000"), u32(6) + hex("A5 02 1000 ABCD"), "0xABCD", DbType::Unknown},
  };
}

static bool is_wanted(const IResultSet& rows, uint64_t row, uint32_t column, const TypeCase& c) {
  const bool null = c.text == tds::kNull;
  const bool ok = rows.column_type(column) == c.kind && rows.is_null(row, column) == null && (null || str(rows.text(row, column)) == c.text);
  if (!ok) printf("   %s: \"%s\" (%s)\n", c.what, str(rows.text(row, column)).substr(0, 80).c_str(), db_type_name(rows.column_type(column)));
  return ok;
}

// A row of all the cases; with `null_bits` the ones that are NULL are marked in front instead.
static Bytes all_columns(const std::vector<TypeCase>& cases) {
  std::vector<tds::Column> list;
  for (const TypeCase& c : cases) list.push_back({c.type, c.what, "things"});
  return tds::columns(list);
}
static Bytes all_values(const std::vector<TypeCase>& cases, bool null_bits) {
  Bytes bits((cases.size() + 7) / 8, '\0'), values;
  for (size_t i = 0; i < cases.size(); ++i) {
    if (null_bits && cases[i].text == tds::kNull) bits[i / 8] = char(bits[i / 8] | 1 << (i % 8));
    else values += cases[i].value;
  }
  return null_bits ? tds::u8(0xD2) + bits + values : tds::row(values);
}

static void test_types() {
  const std::vector<TypeCase> cases = type_cases();
  {   // each by itself
    Bench b;
    CHECK(b.connect() == DbStatus::Ok);
    for (const TypeCase& c : cases) {
      b.server.answers["x"] = tds::columns({{c.type, c.what, "things"}}) + tds::row(c.value) + tds::done(tds::kCount, tds::kSelect, 1);
      const DbStatus status = b.run("x");
      if (status != DbStatus::Ok) {
        printf("   %s: %s: %s\n", c.what, db_status_name(status), b.last_message().c_str());
        CHECK(false);
        b.connect();
        continue;
      }
      CHECK(b.rows->row_count() == 1 && b.rows->column_count() == 1 && str(b.rows->column_name(0)) == c.what && is_wanted(*b.rows, 0, 0, c));
    }
    // What programs read them as.
    const auto one = [&](const char* name) {
      for (const TypeCase& c : cases)
        if (!strcmp(c.what, name)) b.server.answers["x"] = tds::columns({{c.type, "v", ""}}) + tds::row(c.value) + tds::done(tds::kCount, tds::kSelect, 1);
      return b.run("x") == DbStatus::Ok;
    };
    int64_t i = 0;
    double d = 0;
    bool t = false;
    ByteBuffer bytes(b.a);
    CHECK(one("bigint") && b.rows->get_int(0, 0, &i) && i == INT64_MIN && one("bit") && b.rows->get_bool(0, 0, &t) && t && b.rows->get_int(0, 0, &i) && i == 1);
    CHECK(one("floatn 8") && b.rows->get_real(0, 0, &d) && fabs(d - 0.1) < 1e-15 && one("decimal 5") && b.rows->get_real(0, 0, &d) && fabs(d - 123.45) < 1e-9);
    CHECK(one("varbinary") && b.rows->get_bytes(0, 0, &bytes) && bytes.size() == 3 && bytes.view()[1] == 0xAB && one("varbinary, empty") && b.rows->get_bytes(0, 0, &bytes) && bytes.size() == 0);
  }
  for (const size_t packet : {size_t{4096}, size_t{600}, size_t{9}}) {   // all in one row, in packets of several sizes, down to one byte in each
    for (const size_t piece : {~size_t{0}, size_t{1}}) {
      Bench b;
      b.transport.piece = piece;
      CHECK(b.connect() == DbStatus::Ok);
      b.server.answer_packet = packet;
      b.server.answers["x"] = all_columns(cases) + all_values(cases, false) + all_values(cases, true) + all_values(cases, false) + tds::done(tds::kCount, tds::kSelect, 3);
      CHECK(b.run("x") == DbStatus::Ok && b.rows->row_count() == 3 && b.rows->rows_affected() == 3 && str(b.rows->command()) == "SELECT 3");
      for (uint64_t r = 0; b.rows && r < b.rows->row_count(); ++r)
        for (uint32_t c = 0; c < cases.size(); ++c) CHECK(is_wanted(*b.rows, r, c, cases[c]));
    }
  }
  {   // every day there is, against the C library
    TestAllocator a;
    {
      TdsType type;
      type.id = sqlserver::type::kDate;
      type.form = ValueForm::Byte;
      int wrong = 0;
      for (int64_t day = 0; day < 3652059; day += 1) {
        const uint8_t raw[3] = {uint8_t(day), uint8_t(day >> 8), uint8_t(day >> 16)};
        String s(a);
        if (append_value(type, ConstByteView(raw), &s) != ValueText::Ok) ++wrong;
        const time_t when = (day - 719162) * 86400;
        struct tm parts;
        gmtime_r(&when, &parts);
        char expected[40];
        snprintf(expected, sizeof expected, "%04d-%02d-%02d", parts.tm_year + 1900, parts.tm_mon + 1, parts.tm_mday);
        wrong += str(s.view()) != expected;
      }
      CHECK(wrong == 0);
    }
    CHECK(a.live == 0);
  }
  {   // values that do not fit their types, and types that do not exist: the conversation is over
    using namespace tds;
    const std::vector<std::pair<Bytes, Bytes>> bad = {
        {hex("2604"), hex("03 010203")}, {hex("6801"), hex("02 0101")}, {hex("6D08"), hex("05 0102030405")}, {hex("6E08"), hex("05 0102030405")}, {hex("6F08"), hex("05 0102030405")},
        {hex("2410"), hex("04 01020304")}, {hex("6A 05 05 02"), hex("04 01010203")}, {hex("28"), hex("02 0101")}, {hex("28"), hex("03 DBB937")}, {hex("29 07"), hex("03 010203")},
        {hex("29 00"), hex("03 805101")}, {hex("29 08"), hex("00")}, {hex("2B 00"), hex("08 000000 000000 FFFF")}, {hex("2B 00"), hex("08 000000 010000 007F")}, {hex("3D"), hex("00000000 00828B01")},
        {hex("3D"), hex("7F242D70 00000000")}, {hex("3A"), hex("0000 A005")}, {nvarchar_type(), u16(3) + "abc"}, {hex("6A 05 05 27"), hex("00")}, {hex("62 491F0000"), u32(1) + "8"},
        {hex("62 491F0000"), u32(6) + hex("38 09 2A000000")}, {hex("62 491F0000"), u32(6) + hex("62 00 2A000000")}, {hex("62 491F0000"), u32(5) + hex("38 00 2A0000")}, {hex("77"), hex("00")},
        {hex("62 491F0000"), u32(6) + hex("29 01 09 010000")}, {hex("62 491F0000"), u32(7) + hex("38 01 00 2A000000")},
    };
    for (const auto& [type, value] : bad) {
      Bench b;
      CHECK(b.connect() == DbStatus::Ok);
      b.server.answers["x"] = columns({{type, "v", ""}}) + row(value) + done(kCount, kSelect, 1);
      const DbStatus status = b.run("x");
      if (status != DbStatus::Protocol) printf("   type %02x: %s\n", uint8_t(type[0]), db_status_name(status));
      CHECK(status == DbStatus::Protocol && !b.db->is_open() && !b.rows && b.run("x") == DbStatus::Closed);
    }
  }
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

static void test_batches() {
  using namespace tds;
  Bench b;
  CHECK(b.connect() == DbStatus::Ok);
  b.server.answers["two"] = table({"a"}, {{"1"}, {"2"}}, kCount | kMore) + info(0, "printed") + info(50000, "careful", 10) + done(kCount | kMore, kUpdate, 7) + done(kMore, 0xC0) + table({"b", "c"}, {{"x", kNull}});
  CHECK(b.run("two") == DbStatus::Ok && b.rows->column_count() == 2 && str(b.rows->column_name(1)) == "c" && b.cell(0, 0) == "x" && b.rows->is_null(0, 1) && str(b.db->messages()) == "printed\ncareful\n");
  {
    DbResultList all(b.a);
    CHECK(b.db->execute_all("two", &all) == DbStatus::Ok && all.count() == 3 && all[0]->row_count() == 2 && str(all[0]->command()) == "SELECT 2" && all[1]->column_count() == 0 &&
          all[1]->rows_affected() == 7 && str(all[1]->command()) == "UPDATE 7" && str(all[2]->text(0, 0)) == "x");
    // An error in the middle: what came before is kept, and what the server did after it as well; what was cut off by it is not.
    b.server.answers["bad"] = table({"a"}, {{"1"}}, kCount | kMore) + columns({{hex("38"), "n", ""}}) + row(u32(5)) + error(8134, "Divide by zero error encountered.", 16, "", 3) + done(kFailed | kMore, kSelect) +
                              error(547, "second", 16, "p", 9) + done(kFailed | kMore) + table({"z"}, {{"9"}});
    all.clear();
    CHECK(b.db->execute_all("bad", &all) == DbStatus::Server && all.count() == 2 && str(all[0]->text(0, 0)) == "1" && str(all[1]->text(0, 0)) == "9");
    const DbError& e = b.db->last_error();
    CHECK(str(e.message.view()) == "Divide by zero error encountered." && str(e.sqlstate.view()) == "22012" && str(e.detail.view()) == "Msg 8134, Level 16, State 1, Line 3" && str(b.db->messages()) == "second\n");
    CHECK(b.run("bad") == DbStatus::Server && !b.rows && b.db->is_open());
    // Statements that have nothing to show.
    all.clear();
    b.server.answers["CREATE TABLE t (a int)"] = done(0, 0xC6);
    CHECK(b.db->execute_all("CREATE TABLE t (a int)", &all) == DbStatus::Ok && all.count() == 1 && all[0]->column_count() == 0 && str(all[0]->command()) == "CREATE TABLE" && all[0]->rows_affected() == 0);
    CHECK(b.db->messages().empty());
  }
  b.server.answers["INSERT"] = done(kCount, kInsert, 3);
  CHECK(b.run("INSERT") == DbStatus::Ok && b.rows->rows_affected() == 3 && str(b.rows->command()) == "INSERT 3" && b.rows->column_count() == 0);
  // A procedure: its statements end with DONEINPROC, then come what it returned and gave back, then DONEPROC.
  const Bytes returned = u8(0xAC) + u16(0) + b_varchar("@out") + u8(1) + u32(0) + u16(0) + hex("2604") + hex("04 07000000");
  b.server.answers["EXEC p"] = columns({{hex("38"), "n", ""}, {hex("23 FFFFFF7F") + kLatin1, "t", "notes"}}) + hex("A4 0600") + "tables" + hex("A5 0300") + "col" + hex("A9 0200 0100") + row(u32(5) + u8(0)) +
                               done(kCount | kMore, kSelect, 1, 0xFF) + done(kCount | kMore, kUpdate, 2, 0xFF) + hex("79 00000000") + returned + hex("E4 03000000") + "abc" + done(0, 0xE0, 0, 0xFE);
  CHECK(b.run("EXEC p") == DbStatus::Ok && b.rows->rows_affected() == 2 && str(b.rows->command()) == "UPDATE 2");
  {
    DbResultList all(b.a);
    CHECK(b.db->execute_all("EXEC p", &all) == DbStatus::Ok && all.count() == 2 && str(all[0]->text(0, 0)) == "5" && all[0]->is_null(0, 1));
    // COMPUTE, of old servers: the rows before it, what it gives, the rows after it.
    const Bytes alternative = u8(0x88) + u16(1) + u16(7) + u8(1) + u16(1) + u8(0x4D) + u16(1) + u32(0) + u16(0) + hex("38") + b_varchar("");
    b.server.answers["compute"] = columns({{hex("38"), "n", ""}}) + alternative + row(u32(1)) + row(u32(2)) + hex("D3") + u16(7) + u32(3) + row(u32(4)) + hex("D3") + u16(7) + u32(4) + done(kCount, kSelect, 5);
    all.clear();
    CHECK(b.db->execute_all("compute", &all) == DbStatus::Ok && all.count() == 4 && all[0]->row_count() == 2 && str(all[1]->column_name(0)) == "sum" && str(all[1]->text(0, 0)) == "3" &&
          all[2]->row_count() == 1 && str(all[2]->text(0, 0)) == "4" && all[3]->row_count() == 1);
  }
  // An error that the server hangs up after.
  b.server.answers["kill"] = error(596, "Cannot continue the execution because the session is in the kill state.", 21) + done(kFailed);
  CHECK(b.run("kill") == DbStatus::Server && !b.db->is_open() && b.last_message().find("kill state") != std::string::npos);
  CHECK(b.connect() == DbStatus::Ok);
  b.server.answers["severe"] = done(0x100 | kFailed);
  CHECK(b.run("severe") == DbStatus::Server && !b.db->is_open());
  for (const Bytes& nonsense : {hex("42"), row(u32(1)), hex("D3 0100"), error(1, "x").substr(0, 9), info(0, "no end"), hex("E3 0200 01 05"), hex("E3 0400 04 01 7800"), Bytes()}) {
    CHECK(b.connect() == DbStatus::Ok);
    b.server.answers["nonsense"] = nonsense.empty() ? info(1, "x") : nonsense;
    CHECK(b.run("nonsense") == DbStatus::Protocol && !b.db->is_open());
  }
  CHECK(b.connect() == DbStatus::Ok);
  b.server.dropping = true;
  CHECK(b.run("x") == DbStatus::ConnectionLost && !b.db->is_open() && b.last_message() == "the server closed the connection");
  b.db.reset();
  b.rows.reset();
}

static void test_parameters() {
  using namespace tds;
  Bench b;
  b.server.collation = hex("1904D00000");
  CHECK(b.connect() == DbStatus::Ok);
  const std::string longer(4001, 'q'), most(4000, 'q');
  const std::string emoji = [] { std::string s; for (int i = 0; i < 2001; ++i) s += "\xF0\x9F\x98\x80"; return s; }();
  std::vector<uint8_t> blob(9000, 0x5A);
  const uint8_t few[] = {1, 2, 3};
  const DbParam params[] = {DbParam::from_int(-5), DbParam::from_text("O'Brien; \xE2\x82\xAC"), DbParam::null(), DbParam::from_bool(true), DbParam::from_real(0.1), DbParam::from_bytes(ConstByteView(few)),
                            DbParam::from_text(StringView(longer.data(), longer.size())), DbParam::from_bytes(ConstByteView(blob.data(), blob.size())), DbParam::from_text(StringView(most.data(), most.size())),
                            DbParam::from_text(""), DbParam::from_text(StringView(emoji.data(), emoji.size()))};
  b.server.answer = [](const std::string&, const std::vector<FakeSqlServer::Parameter>&) { return done(kCount | kMore, kInsert, 1, 0xFF) + hex("79 00000000") + done(0, 0, 0, 0xFE); };
  CHECK(b.db->execute("INSERT INTO t VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", ArrayView<const DbParam>(params), &b.rows) == DbStatus::Ok && b.rows->rows_affected() == 1 && b.server.last_type == 3);
  CHECK(b.server.sql_log.back() == "INSERT INTO t VALUES (@P1, @P2, NULL, @P4, @P5, @P6, @P7, @P8, @P9, @P10, @P11)");
  CHECK(b.server.declarations == "@P1 bigint,@P2 nvarchar(4000),@P4 bit,@P5 float,@P6 varbinary(8000),@P7 nvarchar(max),@P8 varbinary(max),@P9 nvarchar(4000),@P10 nvarchar(4000),@P11 nvarchar(max)");
  const auto& p = b.server.parameters;
  CHECK(p.size() == 10 && p[0].name == "@P1" && p[0].type == 0x26 && p[0].value == u64(uint64_t(-5)) && p[1].name == "@P2" && narrow(p[1].value) == "O'Brien; \xE2\x82\xAC" && p[1].size == 8000);
  CHECK(p.size() == 10 && p[2].name == "@P4" && p[2].type == 0x68 && p[2].value == u8(1) && p[3].type == 0x6D && p[3].value == hex("9A9999999999B93F") && p[4].type == 0xA5 && p[4].value == hex("010203"));
  CHECK(p.size() == 10 && p[5].size == 0xFFFF && narrow(p[5].value) == longer && p[6].size == 0xFFFF && p[6].value == Bytes(9000, 'Z') && p[7].size == 8000 && narrow(p[7].value) == most);
  CHECK(p.size() == 10 && p[8].value.empty() && p[8].name == "@P10" && p[9].size == 0xFFFF && narrow(p[9].value) == emoji);
  const DbParam nothing[] = {DbParam::null()};
  CHECK(b.db->execute("UPDATE t SET a = ?", ArrayView<const DbParam>(nothing), nullptr) == DbStatus::Ok && b.server.sql_log.back() == "UPDATE t SET a = NULL" && b.server.declarations.empty() && b.server.parameters.empty());
  // Refused before anything is sent.
  const size_t sent = b.server.sql_log.size();
  const DbParam nan[] = {DbParam::from_real(__builtin_nan(""))}, broken[] = {DbParam::from_text("\xFF")}, one[] = {DbParam::from_int(1)};
  CHECK(b.db->execute("SELECT ?", ArrayView<const DbParam>(nan), nullptr) == DbStatus::InvalidArgument && b.db->execute("SELECT ?", ArrayView<const DbParam>(broken), nullptr) == DbStatus::InvalidArgument);
  CHECK(b.db->execute("SELECT ?, ?", ArrayView<const DbParam>(one), nullptr) == DbStatus::InvalidArgument && b.last_message() == "the SQL has 2 parameter markers (?) but 1 values were given");
  CHECK(b.db->execute("SELECT ?") == DbStatus::InvalidArgument && b.db->execute("SELECT '\xC3'") == DbStatus::InvalidArgument && b.db->is_open());
  const std::vector<DbParam> many(2099, DbParam::from_int(1));
  CHECK(b.db->execute("x", ArrayView<const DbParam>(many.data(), many.size()), nullptr) == DbStatus::InvalidArgument && b.server.sql_log.size() == sent);
  CHECK(b.db->execute("SELECT '?', [?] ?? 1") == DbStatus::Ok && b.server.sql_log.back() == "SELECT '?', [?] ? 1" && b.server.last_type == 1);
}

static void test_session() {
  using namespace tds;
  Bench b;
  CHECK(b.connect() == DbStatus::Ok);
  b.server.answer = [&](const std::string& sql, const std::vector<FakeSqlServer::Parameter>&) -> Bytes {
    if (sql == "BEGIN TRANSACTION") {
      b.server.transaction = 0x1122334455667788;
      return env(8, u8(8) + u64(b.server.transaction) + u8(0)) + done();
    }
    if (sql == "COMMIT TRANSACTION" || sql == "ROLLBACK TRANSACTION") {
      if (!b.server.transaction) return error(3902, "The COMMIT TRANSACTION request has no corresponding BEGIN TRANSACTION.") + done(kFailed);
      const Bytes old = u64(b.server.transaction);
      b.server.transaction = 0;
      return env(sql[0] == 'C' ? 9 : 10, u8(0) + u8(8) + old) + done();
    }
    if (sql == "USE [other]]db]") return env_text(1, "other]db", "shop") + info(5701, "Changed database context to 'other]db'.") + done();
    if (sql.find("DB_NAME()") != std::string::npos) return table({"", ""}, {{"shop", "dbo"}});
    if (sql == "doomed") {   // a deadlock ends the transaction as well
      b.server.transaction = 0;
      return error(1205, "Transaction was deadlocked.", 13) + env(17, u8(0) + u8(8) + u64(1)) + done(kFailed);
    }
    return done();
  };
  CHECK(!b.db->in_transaction() && b.db->begin() == DbStatus::Ok && b.db->in_transaction() && b.db->execute("x") == DbStatus::Ok && b.server.seen_transaction == 0x1122334455667788);
  CHECK(b.db->commit() == DbStatus::Ok && !b.db->in_transaction() && b.db->begin() == DbStatus::Ok && b.db->rollback() == DbStatus::Ok && !b.db->in_transaction());
  CHECK(b.db->commit() == DbStatus::Server && str(b.db->last_error().sqlstate.view()) == "25000" && b.db->begin() == DbStatus::Ok && b.db->execute("doomed") == DbStatus::Server && !b.db->in_transaction());
  CHECK(b.db->execute("x") == DbStatus::Ok);
  CHECK(b.db->use_database("other]db") == DbStatus::Ok && b.db->messages().empty() && b.db->use_database("") == DbStatus::InvalidArgument);
  String database(b.a), schema(b.a);
  CHECK(b.db->current_scope(&database, &schema) == DbStatus::Ok && str(database.view()) == "shop" && str(schema.view()) == "dbo");
}

static void test_limits() {
  using namespace tds;
  Bench b;
  ConnectionOptions o = options(b.a);
  o.max_result_bytes = 4096;
  CHECK(b.connect(o) == DbStatus::Ok);
  const std::vector<std::vector<std::string>> many(1000, {"0123456789"});
  b.server.answers["many"] = table({"a"}, many);
  CHECK(b.run("many") == DbStatus::TooLarge && !b.rows && b.db->is_open() && b.db->last_error().status == DbStatus::TooLarge && b.db->ping() == DbStatus::Ok);
  b.server.answers["big"] = columns({{nvarchar_type(0xFFFF), "a", ""}}) + row(chunks(Bytes(100000, 'x'), 5000, false)) + done(kCount, kSelect, 1);
  CHECK(b.run("big") == DbStatus::TooLarge && b.db->ping() == DbStatus::Ok);
  {
    DbResultList all(b.a);
    b.server.answers["some"] = table({"a"}, {{"1"}}, kCount | kMore) + table({"a"}, many, kCount | kMore) + table({"a"}, {{"3"}});
    CHECK(b.db->execute_all("some", &all) == DbStatus::TooLarge && all.count() == 1 && b.db->ping() == DbStatus::Ok);
    b.server.answers["counts"].clear();
    for (int i = 0; i < 100; ++i) b.server.answers["counts"] += done(kCount | (i < 99 ? uint32_t(kMore) : 0), kUpdate, 1);
    all.clear();
    CHECK(b.db->execute_all("counts", &all) == DbStatus::TooLarge && all.count() == 16 && b.run("counts") == DbStatus::Ok);
  }
  // An error wins over the size.
  b.server.answers["both"] = table({"a"}, many, kCount | kMore) + error(50000, "no") + done(kFailed);
  CHECK(b.run("both") == DbStatus::Server && b.last_message() == "no");
  b.server.answers["chatter"].clear();
  for (int i = 0; i < 700; ++i) b.server.answers["chatter"] += info(0, std::string(2000, 'm'));
  b.server.answers["chatter"] += done();
  CHECK(b.run("chatter") == DbStatus::Ok && b.db->messages().size() >= SqlServerConnection::kMaxParameters && b.db->messages().size() < (1u << 20) + 4096);
}

static void test_cancelling() {
  using namespace tds;
  {   // the server says nothing yet
    Bench b;
    CHECK(b.connect() == DbStatus::Ok);
    b.server.answer = [](const std::string&, const auto&) { return Bytes(); };
    int waits = 0;
    b.server.on_wait = [&] { if (++waits == 3) b.db->request_cancel(); };
    CHECK(b.run("WAITFOR DELAY '1:00'") == DbStatus::Cancelled && b.server.attentions == 1 && b.db->is_open() && b.db->last_error().status == DbStatus::Cancelled && !b.rows);
    // What SQL Server 2022 says: the stopped statement ends with the error bit and no error, and the acknowledgement is a message of its own.
    for (const bool rows_before : {false, true}) {
      b.server.interrupted_first = true;
      b.server.interrupted_rows = rows_before;
      waits = 0;
      b.server.attentions = 0;
      CHECK(b.run("WAITFOR DELAY '1:00'") == DbStatus::Cancelled && b.server.attentions == 1 && b.db->is_open() && b.db->last_error().status == DbStatus::Cancelled && !b.rows);
    }
    b.server.interrupted_first = false;
    b.server.on_wait = nullptr;
    b.server.answer = nullptr;
    CHECK(b.db->ping() == DbStatus::Ok);
    b.server.attentions = 1;
    b.db->request_cancel();   // too late for that one, and it must not stop the next
    CHECK(b.db->ping() == DbStatus::Ok && b.server.attentions == 1);
  }
  for (const bool in_one_message : {true, false}) {   // in the middle of rows, which end between two rows or in the middle of a value
    for (const bool cut : {false, true}) {
      if (in_one_message && cut) continue;
      Bench b;
      CHECK(b.connect() == DbStatus::Ok);
      b.server.silent = true;
      const Bytes some = columns({{hex("38"), "n", ""}}) + row(u32(1)) + row(u32(2));
      bool asked = false;
      b.server.on_wait = [&] {
        if (!asked) {   // a first packet that is not the end of its message
          asked = true;
          Bytes first = b.server.packets_of(some);
          first[1] = 0;
          b.server.out += first;
        } else if (b.server.attentions == 0) {
          b.db->request_cancel();
        } else if (in_one_message) {
          b.server.say(row(u32(3)) + error(0, "ignored", 11) + done(kAttention | kFailed, kSelect, 3));
        } else {
          b.server.out += b.server.packets_of(cut ? row(u32(3)).substr(0, 3) : row(u32(3)));
          b.server.say(done(kAttention));
        }
      };
      CHECK(b.run("rows") == DbStatus::Cancelled && b.server.attentions == 1 && b.db->is_open() && !b.rows);
      b.server.silent = false;
      b.server.on_wait = nullptr;
      b.server.answers["after"] = table({"a"}, {{"1"}});
      CHECK(b.run("after") == DbStatus::Ok && b.cell(0, 0) == "1");
    }
  }
  {   // the answer was faster: it counts, and the confirmation that comes after it is taken out of the way
    Bench b;
    CHECK(b.connect() == DbStatus::Ok);
    b.server.answer = [](const std::string&, const auto&) { return Bytes(); };
    b.server.on_wait = [&] {
      b.db->request_cancel();
      if (b.server.attentions == 0) {
        Bytes first = b.server.packets_of(table({"a"}, {{"1"}, {"2"}}));
        b.server.out += first;
      }
    };
    // (in packets, so that the request is seen between two of them)
    b.server.answer_packet = 20;
    CHECK(b.run("quick") == DbStatus::Ok && b.rows->row_count() == 2 && b.server.attentions == 1 && b.cell(1, 0) == "2");
    b.server.on_wait = nullptr;
    b.server.answer = nullptr;
    CHECK(b.db->ping() == DbStatus::Ok);
  }
  {   // out of time: stopped in the same way
    Bench b;
    ConnectionOptions o = options(b.a);
    o.query_timeout_ms = 500;
    CHECK(b.connect(o) == DbStatus::Ok);
    b.server.answer = [](const std::string&, const auto&) { return Bytes(); };
    int waits = 0;
    b.server.on_wait = [&] { ++waits; };
    CHECK(b.run("slow") == DbStatus::Timeout && b.server.attentions == 1 && b.db->is_open() && waits == 5 && b.db->last_error().status == DbStatus::Timeout);
    b.server.silent = true;   // now it does not react to the attention either
    waits = 0;
    CHECK(b.run("slow") == DbStatus::Timeout && !b.db->is_open() && waits == 55);
  }
  {   // the connection breaks while the server is to stop
    Bench b;
    CHECK(b.connect() == DbStatus::Ok);
    b.server.silent = true;
    b.server.on_wait = [&] {
      if (b.server.attentions) b.server.dropped = true;
      b.db->request_cancel();
    };
    CHECK(b.run("x") == DbStatus::ConnectionLost && !b.db->is_open());
  }
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

static bool has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

static void test_catalog() {
  using namespace tds;
  Bench b;
  CHECK(b.connect() == DbStatus::Ok);
  const DbCatalogShape shape = b.db->catalog_shape();
  CHECK(shape.databases && shape.schemas && shape.cross_database && shape.objects.size() == 6 && shape.table_parts.size() == 5 && shape.objects[0] == DbObjectKind::Table);
  std::string last_sql;
  std::vector<FakeSqlServer::Parameter> last_parameters;
  const std::string n = kNull;
  b.server.answer = [&](const std::string& sql, const std::vector<FakeSqlServer::Parameter>& p) -> Bytes {
    last_sql = sql;
    last_parameters = p;
    if (has(sql, "SCHEMA_NAME()")) return table({"", ""}, {{"shop", "dbo"}});
    if (has(sql, "FROM sys.databases d ORDER")) return table({"a", "b", "c", "d"}, {{"master", "", n, "1"}, {"shop", "", n, "0"}, {"old", "offline", n, "0"}});
    if (has(sql, "FROM sys.databases d WHERE")) return table({"a", "b"}, {{"shop", "Latin1_General_CI_AS"}});
    if (has(sql, "database_principals")) return table({"a", "b"}, {{"sales", "dbo"}});
    if (has(sql, "p.class = 3")) return table({"a", "b", "c", "d"}, {{"dbo", "", n, "0"}, {"sales", "", "What we sell", "0"}, {"sys", "", n, "1"}});
    if (has(sql, "o.type IN ('U')")) return table({"a", "b", "c", "d"}, {{"orders", "", "All of them", "0"}, {"spt_values", "", n, "1"}});
    if (has(sql, "o.type IN ('FN'")) return table({"a", "b", "c", "d"}, {{"total", "scalar", n, "0"}});
    if (has(sql, "q.start_value")) return table(std::vector<std::string>(13, "x"), {{"decimal", "sys", "0", "9", "18", "0", "1", "2", "-5", "100", "1", "1", "20"}});
    if (has(sql, "FROM [shop].sys.sequences") || has(sql, "FROM sys.sequences")) return table({"a", "b", "c", "d"}, {{"numbers", "bigint", n, "0"}});
    if (has(sql, "t.is_table_type")) {
      return table(std::vector<std::string>(9, "x"), {{"Ids", n, "", "0", "-1", "0", "0", "1", n}, {"Phone", "varchar", "", "0", "20", "0", "0", "0", "A number"}, {"Point", n, "", "0", "-1", "0", "0", "0", n}});
    }
    if (has(sql, "type_table_object_id")) {
      const std::string which = narrow(p[1].value);
      if (which == "Ids") return table(std::vector<std::string>(10, "x"), {{n, "", "0", "-1", "0", "0", "0", "77", n, n}});
      if (which == "Phone") return table(std::vector<std::string>(10, "x"), {{"varchar", "", "0", "20", "0", "0", "0", n, n, n}});
      return table(std::vector<std::string>(10, "x"), {{n, "", "0", "-1", "0", "0", "1", n, "Shapes", "Shapes.Point"}});
    }
    if (has(sql, "SELECT o.object_id FROM")) {
      const std::string which = narrow(p[1].value);
      return table({"id"}, which == "orders" ? std::vector<std::vector<std::string>>{{"42"}} : which == "history" ? std::vector<std::vector<std::string>>{{"43"}} : std::vector<std::vector<std::string>>{});
    }
    const int64_t id = p.empty() ? 0 : int64_t(uint8_t(p.back().value[0]));
    if (has(sql, "c.is_rowguidcol")) {
      const std::string usual = "Latin1_General_CI_AS";
      //      name, type, schema, user, length, precision, scale, NULL, seed, step, computed, stored, default, its text, unnamed, collation, usual, guid, sparse, stream, xml schema, name, document, generated, hidden
      if (id == 77) return table(std::vector<std::string>(25, "x"), {{"id", "int", "sys", "0", "4", "10", "0", "0", n, n, n, n, n, n, n, n, usual, "0", "0", "0", n, n, "0", "0", "0"}});
      return table(std::vector<std::string>(25, "x"),
                   {{"id", "int", "sys", "0", "4", "10", "0", "0", "1", "10", n, n, n, n, n, n, usual, "0", "0", "0", n, n, "0", "0", "0"},
                    {"na]me", "nvarchar", "sys", "0", "80", "0", "0", "1", n, n, n, n, "DF_name", "(N'?')", "0", "Japanese_CI_AS", usual, "0", "1", "0", n, n, "0", "0", "0"},
                    {"price", "decimal", "sys", "0", "9", "10", "2", "0", n, n, n, n, "DF__x", "((0))", "1", n, usual, "0", "0", "0", n, n, "0", "0", "0"},
                    {"tax", "decimal", "sys", "0", "9", "10", "2", "0", n, n, "([price]*(0.2))", "1", n, n, n, n, usual, "0", "0", "0", n, n, "0", "0", "0"},
                    {"phone", "Phone", "sales", "1", "20", "0", "0", "1", n, n, n, n, n, n, n, usual, usual, "0", "0", "0", n, n, "0", "0", "0"},
                    {"doc", "xml", "sys", "0", "-1", "0", "0", "1", n, n, n, n, n, n, n, n, usual, "0", "0", "0", "dbo", "Docs", "1", "0", "0"},
                    {"since", "datetime2", "sys", "0", "8", "27", "7", "0", n, n, n, n, n, n, n, n, usual, "0", "0", "0", n, n, "0", "1", "1"},
                    {"until", "datetime2", "sys", "0", "8", "27", "7", "0", n, n, n, n, n, n, n, n, usual, "0", "0", "0", n, n, "0", "2", "0"}});
    }
    if (has(sql, "t.temporal_type")) return table(std::vector<std::string>(7, "x"), {{"2", "dbo", "orders_before", "since", "until", "0", "0"}});
    if (has(sql, "c.object_id = ? ORDER") || has(sql, "c.object_id = @P1 ORDER")) {
      return table(std::vector<std::string>(10, "x"), {{"id", "int", "sys", "0", "4", "10", "0", "0", "1", "The number"}, {"name", "nvarchar", "sys", "0", "80", "0", "0", "1", "0", n},
                                                       {"note", "varchar", "sys", "0", "-1", "0", "0", "1", "0", n}, {"phone", "Phone", "sales", "1", "20", "0", "0", "1", "0", n},
                                                       {"at", "datetimeoffset", "sys", "0", "10", "34", "7", "1", "0", n}, {"hash", "binary", "sys", "0", "32", "0", "0", "1", "0", n}});
    }
    if (has(sql, "SELECT o.parent_object_id")) {
      const std::string which = narrow(p[1].value);
      return table({"a", "b", "c"}, {{"42", which == "FK_customer" ? "F" : which == "CK_price" ? "C" : "PK", "orders"}});
    }
    if (has(sql, "FROM sys.indexes i JOIN")) return table({"a", "b"}, {{"42", "orders"}});
    if (has(sql, "i.is_hypothetical")) {
      //      name, type, unique, primary, constraint, filter, disabled, unnamed, column, descending, included, fill, ignore, type, buckets
      if (id == 77) return table(std::vector<std::string>(15, "x"), {{"PK__Ids", "1", "1", "1", "0", n, "0", "1", "id", "0", "0", "0", "1", "CLUSTERED", "0"}});
      return table(std::vector<std::string>(15, "x"),
                   {{"PK_orders", "1", "1", "1", "0", n, "0", "0", "id", "0", "0", "80", "0", "CLUSTERED", "0"},
                    {"PK_orders", "1", "1", "1", "0", n, "0", "0", "line", "1", "0", "80", "0", "CLUSTERED", "0"},
                    {"UQ__name", "2", "1", "0", "1", n, "0", "1", "name", "0", "0", "0", "0", "NONCLUSTERED", "0"},
                    {"IX_when", "2", "0", "0", "0", "([price]>(0))", "1", n, "since", "1", "0", "0", "0", "NONCLUSTERED", "0"},
                    {"IX_when", "2", "0", "0", "0", "([price]>(0))", "1", n, "price", "0", "1", "0", "0", "NONCLUSTERED", "0"},
                    {"IX_xml", "3", "0", "0", "0", n, "0", n, "doc", "0", "0", "0", "0", "XML", "0"},
                    {"IX_store", "6", "0", "0", "0", n, "0", n, "price", "0", "1", "0", "0", "NONCLUSTERED COLUMNSTORE", "0"}});
    }
    if (has(sql, "check_constraints")) {
      if (id == 77) return table({"a", "b", "c", "d"}, {{"CK__Ids", "([id]>(0))", "1", "0"}});
      return table({"a", "b", "c", "d"}, {{"CK_price", "([price]>=(0))", "0", "1"}});
    }
    if (has(sql, "foreign_keys")) {
      return table(std::vector<std::string>(9, "x"), {{"FK_customer", "sales", "customers", "customer", "id", "1", "0", "0", "0"}, {"FK_pair", "dbo", "pairs", "a", "x", "0", "2", "0", "1"},
                                                      {"FK_pair", "dbo", "pairs", "b", "y", "0", "2", "0", "1"}});
    }
    if (has(sql, "sys.triggers")) return table(std::vector<std::string>(6, "x"), {{"audit", "0", "0", "INSERT", "Keeps books", "0"}, {"audit", "0", "0", "UPDATE", "Keeps books", "0"}, {"guard", "1", "1", "DELETE", n, "0"}});
    if (has(sql, "all_sql_modules")) {
      const std::string which = narrow(p[1].value);
      return table({"a"}, which == "secret" ? std::vector<std::vector<std::string>>{{n}} : which == "gone" ? std::vector<std::vector<std::string>>{} : std::vector<std::vector<std::string>>{{"CREATE VIEW v AS SELECT 1 AS a"}});
    }
    return error(208, "Invalid object name: " + sql) + done(kFailed);
  };
  DbObjectList list(b.a);
  const auto listed = [&](DbObjectKind kind, const DbScope& scope) {
    const DbStatus status = b.db->list_objects(kind, scope, &list);
    if (status != DbStatus::Ok) printf("   %s: %s\n", db_status_name(status), b.last_message().c_str());
    return status == DbStatus::Ok;
  };
  const auto item = [&](size_t i, const char* name, const char* detail, const char* comment = "") {
    const bool ok = i < list.count() && str(list[i].name.view()) == name && str(list[i].detail.view()) == detail && str(list[i].comment.view()) == comment;
    if (!ok && i < list.count()) printf("   \"%s\" \"%s\" \"%s\"\n", list[i].name.c_str(), list[i].detail.c_str(), list[i].comment.c_str());
    return ok;
  };
  const DbScope orders{"shop", "dbo", "orders"};
  CHECK(listed(DbObjectKind::Database, DbScope()) && list.count() == 3 && item(0, "master", "") && list[0].system && item(1, "shop", "") && !list[1].system && item(2, "old", "offline"));
  CHECK(listed(DbObjectKind::Schema, DbScope{"sh]op", "", ""}) && has(last_sql, "FROM [sh]]op].sys.schemas") && list.count() == 3 && item(1, "sales", "", "What we sell") && list[2].system && list[0].kind == DbObjectKind::Schema);
  CHECK(listed(DbObjectKind::Table, DbScope{"shop", "dbo", ""}) && list.count() == 2 && item(0, "orders", "", "All of them") && list[1].system && has(last_sql, "[shop].sys.all_objects") &&
        last_parameters.size() == 1 && narrow(last_parameters[0].value) == "dbo");
  CHECK(listed(DbObjectKind::Table, DbScope()) && has(last_sql, "FROM sys.all_objects") && narrow(last_parameters[0].value) == "dbo");   // (wherever names lead to now)
  CHECK(listed(DbObjectKind::Function, orders) && item(0, "total", "scalar") && listed(DbObjectKind::Sequence, orders) && item(0, "numbers", "bigint"));
  CHECK(listed(DbObjectKind::Type, orders) && list.count() == 3 && item(0, "Ids", "table") && item(1, "Phone", "varchar(20)", "A number") && item(2, "Point", "CLR"));
  CHECK(listed(DbObjectKind::Column, orders) && list.count() == 6 && item(0, "id", "int", "The number") && list[0].primary_key && !list[0].nullable && item(1, "name", "nvarchar(40)") && !list[1].primary_key && list[1].nullable);
  CHECK(item(2, "note", "varchar(max)") && item(3, "phone", "sales.Phone") && item(4, "at", "datetimeoffset(7)") && item(5, "hash", "binary(32)") && last_parameters.size() == 1 && last_parameters[0].value == u64(42));
  CHECK(listed(DbObjectKind::Key, orders) && list.count() == 3 && item(0, "PK_orders", "PRIMARY KEY (id, line DESC)") && item(1, "UQ__name", "UNIQUE (name)") && item(2, "CK_price", "CHECK ([price]>=(0)) (disabled)"));
  CHECK(listed(DbObjectKind::Index, orders) && list.count() == 3 && item(0, "IX_when", "(since DESC) include (price) where ([price]>(0)) (disabled)") && item(1, "IX_xml", "XML (doc)") && item(2, "IX_store", "columnstore (price)"));
  CHECK(listed(DbObjectKind::ForeignKey, orders) && list.count() == 2 && item(0, "FK_customer", "(customer) REFERENCES sales.customers (id) ON DELETE CASCADE") &&
        item(1, "FK_pair", "(a, b) REFERENCES dbo.pairs (x, y) ON UPDATE SET NULL (disabled)"));
  CHECK(listed(DbObjectKind::Trigger, orders) && list.count() == 2 && item(0, "audit", "AFTER INSERT, UPDATE", "Keeps books") && item(1, "guard", "INSTEAD OF DELETE (disabled)") && has(last_sql, "AND o.name = @P2"));
  CHECK(listed(DbObjectKind::Trigger, DbScope{"", "dbo", ""}) && !has(last_sql, "@P2"));
  CHECK(listed(DbObjectKind::Column, DbScope{"shop", "dbo", "nothing"}) && list.count() == 0);
  CHECK(b.db->list_objects(DbObjectKind::Column, DbScope{"shop", "dbo", ""}, &list) == DbStatus::InvalidArgument && b.db->list_objects(DbObjectKind::Collection, orders, &list) == DbStatus::NotSupported);

  String text(b.a);
  const auto defined = [&](DbObjectKind kind, const char* name, const char* expected) {
    const DbStatus status = b.db->object_definition(kind, DbScope{"", "dbo", name}, &text);
    const bool ok = status == DbStatus::Ok && str(text.view()) == expected;
    if (!ok) printf("   %s %s\n%s\n", db_status_name(status), b.last_message().c_str(), text.c_str());
    return ok;
  };
  CHECK(defined(DbObjectKind::Table, "orders",
                "CREATE TABLE [dbo].[orders] (\n"
                "    [id] int IDENTITY(1,10) NOT NULL,\n"
                "    [na]]me] nvarchar(40) COLLATE Japanese_CI_AS SPARSE NULL CONSTRAINT [DF_name] DEFAULT (N'?'),\n"
                "    [price] decimal(10,2) NOT NULL DEFAULT ((0)),\n"
                "    [tax] AS ([price]*(0.2)) PERSISTED NOT NULL,\n"
                "    [phone] [sales].[Phone] NULL,\n"
                "    [doc] xml(DOCUMENT [dbo].[Docs]) NULL,\n"
                "    [since] datetime2(7) GENERATED ALWAYS AS ROW START HIDDEN NOT NULL,\n"
                "    [until] datetime2(7) GENERATED ALWAYS AS ROW END NOT NULL,\n"
                "    PERIOD FOR SYSTEM_TIME ([since], [until]),\n"
                "    CONSTRAINT [PK_orders] PRIMARY KEY CLUSTERED ([id], [line] DESC) WITH (FILLFACTOR = 80),\n"
                "    UNIQUE NONCLUSTERED ([name]),\n"
                "    CONSTRAINT [CK_price] CHECK ([price]>=(0)),\n"
                "    CONSTRAINT [FK_customer] FOREIGN KEY ([customer]) REFERENCES [sales].[customers] ([id]) ON DELETE CASCADE,\n"
                "    CONSTRAINT [FK_pair] FOREIGN KEY ([a], [b]) REFERENCES [dbo].[pairs] ([x], [y]) ON UPDATE SET NULL\n"
                ") WITH (SYSTEM_VERSIONING = ON (HISTORY_TABLE = [dbo].[orders_before]));\n"
                "CREATE NONCLUSTERED INDEX [IX_when] ON [dbo].[orders] ([since] DESC) INCLUDE ([price]) WHERE ([price]>(0));\n"
                "ALTER INDEX [IX_when] ON [dbo].[orders] DISABLE;\n"
                "-- the index [IX_xml] is of the type XML, which has statements of its own\n"
                "CREATE NONCLUSTERED COLUMNSTORE INDEX [IX_store] ON [dbo].[orders] ([price]);\n"
                "ALTER TABLE [dbo].[orders] NOCHECK CONSTRAINT [CK_price];\n"
                "ALTER TABLE [dbo].[orders] NOCHECK CONSTRAINT [FK_pair];\n"));
  CHECK(defined(DbObjectKind::View, "v", "CREATE VIEW v AS SELECT 1 AS a"));
  CHECK(defined(DbObjectKind::Type, "Phone", "CREATE TYPE [dbo].[Phone] FROM varchar(20) NOT NULL;\n") && defined(DbObjectKind::Type, "Point", "CREATE TYPE [dbo].[Point] EXTERNAL NAME [Shapes].[Shapes.Point];\n"));
  CHECK(defined(DbObjectKind::Type, "Ids", "CREATE TYPE [dbo].[Ids] AS TABLE (\n    [id] int NOT NULL,\n    PRIMARY KEY CLUSTERED ([id]) WITH (IGNORE_DUP_KEY = ON),\n    CHECK ([id]>(0))\n);\n"));
  CHECK(defined(DbObjectKind::Sequence, "numbers", "CREATE SEQUENCE [dbo].[numbers] AS decimal(18,0) START WITH 1 INCREMENT BY 2 MINVALUE -5 MAXVALUE 100 CYCLE CACHE 20;\n"));
  CHECK(defined(DbObjectKind::Key, "PK_orders", "ALTER TABLE [dbo].[orders] ADD CONSTRAINT [PK_orders] PRIMARY KEY CLUSTERED ([id], [line] DESC) WITH (FILLFACTOR = 80);\n"));
  CHECK(defined(DbObjectKind::Key, "CK_price", "ALTER TABLE [dbo].[orders] ADD CONSTRAINT [CK_price] CHECK ([price]>=(0));\n"));
  CHECK(defined(DbObjectKind::ForeignKey, "FK_customer", "ALTER TABLE [dbo].[orders] ADD CONSTRAINT [FK_customer] FOREIGN KEY ([customer]) REFERENCES [sales].[customers] ([id]) ON DELETE CASCADE;\n"));
  CHECK(defined(DbObjectKind::Index, "IX_store", "CREATE NONCLUSTERED COLUMNSTORE INDEX [IX_store] ON [dbo].[orders] ([price]);\n"));
  CHECK(defined(DbObjectKind::Schema, "sales", "CREATE SCHEMA [sales] AUTHORIZATION [dbo];\n") && defined(DbObjectKind::Database, "shop", "CREATE DATABASE [shop] COLLATE Latin1_General_CI_AS;\n"));
  CHECK(b.db->object_definition(DbObjectKind::Procedure, DbScope{"", "dbo", "secret"}, &text) == DbStatus::NotSupported && has(b.last_message(), "encrypted") && text.empty());
  CHECK(b.db->object_definition(DbObjectKind::Procedure, DbScope{"", "dbo", "gone"}, &text) == DbStatus::InvalidArgument && b.db->object_definition(DbObjectKind::Table, DbScope{"", "dbo", "gone"}, &text) == DbStatus::InvalidArgument);
  CHECK(b.db->object_definition(DbObjectKind::Column, orders, &text) == DbStatus::NotSupported && b.db->object_definition(DbObjectKind::Table, DbScope(), &text) == DbStatus::InvalidArgument);

  CHECK(b.db->select_statement(DbObjectKind::Table, orders, 100, &text) && str(text.view()) == "SELECT TOP (100) * FROM [shop].[dbo].[orders]");
  CHECK(b.db->select_statement(DbObjectKind::View, DbScope{"", "", "v"}, 5, &text) && str(text.view()) == "SELECT TOP (5) * FROM [v]");
  CHECK(b.db->select_statement(DbObjectKind::View, DbScope{"a", "", "v]"}, 5, &text) && str(text.view()) == "SELECT TOP (5) * FROM [a]..[v]]]" && !b.db->select_statement(DbObjectKind::Procedure, orders, 5, &text));
  CHECK(b.server.transaction == 0);

  {   // 2008 R2 has no sequences and is not asked about newer things
    const auto answer = b.server.answer;
    b.server.major = 10;
    CHECK(b.connect() == DbStatus::Ok && listed(DbObjectKind::Sequence, orders) && list.count() == 0);
    b.server.answer = [&](const std::string& sql, const std::vector<FakeSqlServer::Parameter>& p) {
      CHECK(!has(sql, "hash_indexes") && !has(sql, "temporal") && !has(sql, "generated_always"));
      return answer(sql, p);
    };
    CHECK(b.db->object_definition(DbObjectKind::Table, orders, &text) == DbStatus::Ok && !has(str(text.view()), "SYSTEM_VERSIONING"));
    // Azure SQL Database: one database at a time.
    b.server.answer = answer;
    b.server.major = 12;
    b.server.edition = 5;
    CHECK(b.connect() == DbStatus::Ok && !b.db->catalog_shape().cross_database && b.db->catalog_shape().databases);
    const size_t asked = b.server.sql_log.size();
    CHECK(b.db->list_objects(DbObjectKind::Table, DbScope{"other", "dbo", ""}, &list) == DbStatus::NotSupported && b.db->use_database("other") == DbStatus::NotSupported && b.db->use_database("SHOP") == DbStatus::Ok &&
          b.server.sql_log.size() == asked);
    CHECK(listed(DbObjectKind::Table, DbScope{"shop", "dbo", ""}) && listed(DbObjectKind::Sequence, orders) && list.count() == 1);
    CHECK(b.db->object_definition(DbObjectKind::Table, orders, &text) == DbStatus::Ok && has(str(text.view()), "SYSTEM_VERSIONING"));
  }
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

// A stream that gives what is in a string, and then its end. Takes everything.
struct RecordedStream final : stream::StreamBase {
  RecordedStream(const Bytes& b, size_t end) : bytes(b), size(end) {}
  bool can_read() const override { return !closed_; }
  bool can_write() const override { return !closed_; }
  bool can_timeout() const override { return true; }
  stream::StreamStatus read(ByteView buffer, uint64_t* count) override {
    const size_t n = std::min(size_t(buffer.size()), size - position);
    memcpy(buffer.data(), bytes.data() + position, n);
    position += n;
    *count = n;
    return stream::StreamStatus::Ok;
  }
  stream::StreamStatus write(ConstByteView) override { return stream::StreamStatus::Ok; }
  stream::StreamStatus set_read_timeout(uint32_t) override { return stream::StreamStatus::Ok; }
  stream::StreamStatus set_write_timeout(uint32_t) override { return stream::StreamStatus::Ok; }
  const Bytes& bytes;
  size_t size, position = 0;
};
struct RecordedTransport final : IDatabaseTransport {
  RecordedTransport(allocators::IAllocator& a, const Bytes& b, size_t end) : allocator(a), bytes(b), size(end) {}
  allocators::IAllocator& allocator;
  const Bytes& bytes;
  size_t size;
  DbStatus open(const Endpoint&, const TlsProbe*, UniquePointer<stream::IStream>* out, bool* encrypted, DbError*) override {
    *encrypted = false;
    *out = UniquePointer<stream::IStream>(UniquePointer<RecordedStream>::make(allocator, bytes, size));
    return DbStatus::Ok;
  }
};

// Logs in and runs two statements over what a server once said; gives how many of the three worked.
static int replay(const Bytes& bytes, size_t end) {
  TestAllocator a;
  int worked = 0;
  {
    RecordedTransport transport(a, bytes, end);
    SqlServerDriver driver(a);
    UniquePointer<IConnection> db;
    if (driver.connect(options(a), transport, &db, nullptr) == DbStatus::Ok) {
      worked = 1;
      DbResultList all(a);
      for (int i = 0; i < 2; ++i) {
        const DbStatus status = db->execute_all("x", &all);
        worked += status == DbStatus::Ok;
        CHECK(status != DbStatus::OutOfMemory);
        if (!db->is_open()) CHECK(status != DbStatus::Ok && db->last_error().status == status);
      }
      for (const UniquePointer<IResultSet>& r : all)
        for (uint64_t row = 0; row < r->row_count(); ++row)
          for (uint32_t c = 0; c < r->column_count(); ++c) CHECK(valid_utf8(r->text(row, c)));
    }
  }
  CHECK(a.live == 0);
  return worked;
}

static void test_broken_bytes() {
  using namespace tds;
  // What the server says to a login and to two statements.
  Bytes said;
  size_t after_login = 0;
  {
    std::vector<TypeCase> cases = type_cases();
    for (TypeCase& c : cases)
      if (c.value.size() > 4000) c.value = c.type[0] == '\xE7' ? chunks(wide("shorter"), 5, false) : chunks("shorter", 3, true), c.text = "shorter";
    Bench b;
    b.server.answer_packet = 700;
    CHECK(b.connect() == DbStatus::Ok);
    after_login = b.server.out.size();
    b.server.answers["x"] = all_columns(cases) + all_values(cases, false) + all_values(cases, true) + done(kCount | kMore, kSelect, 2) + info(0, "hello") + env(8, u8(8) + u64(1) + u8(0)) + env(9, u8(0) + u8(8) + u64(1)) +
                            hex("A9 0200 0100") + table({"a", "b"}, {{"1", kNull}, {"2", "3"}}, kCount | kMore) + done(kCount, kUpdate, 4);
    CHECK(b.run("x") == DbStatus::Ok && b.run("x") == DbStatus::Ok);
    said = b.server.out;
  }
  CHECK(replay(said, said.size()) == 3);
  for (size_t end = 0; end < said.size(); end += end < after_login + 300 ? 1 : 3) {
    const int worked = replay(said, end);
    if (worked > 2) printf("   cut at %zu of %zu: %d\n", end, said.size(), worked);
    CHECK(worked < 3);
  }
  // Every bit: whatever comes of it, nothing is read that is not there and nothing is lost. (The second statement says the same as the first.)
  const size_t once = after_login + (said.size() - after_login) / 2;
  for (size_t at = 0; at < once; ++at)
    for (int bit = 0; bit < 8; ++bit) {
      Bytes changed = said;
      changed[at] = char(changed[at] ^ (1 << bit));
      (void)replay(changed, changed.size());
    }
  // Noise in several places at once.
  uint32_t seed = 12345;
  const auto random = [&] { return seed = seed * 1103515245 + 12345, seed >> 8; };
  for (int i = 0; i < 4000; ++i) {
    Bytes changed = said;
    for (int k = 0; k < 4; ++k) changed[after_login + random() % (said.size() - after_login)] = char(random());
    (void)replay(changed, changed.size());
  }
}

static void test_no_memory() {
  using namespace tds;
  // Memory runs out after ever more allocations: an error, never a crash, and what was allocated is given back.
  bool finished = false;
  for (int allowed = 0; allowed < 400 && !finished; ++allowed) {
    Bench b;
    b.server.answers["x"] = table({"a"}, {{"1"}, {kNull}}, kCount | kMore) + info(0, "hello") + table({"b"}, {{"caf\xC3\xA9"}});
    ConnectionOptions o = options(b.a);
    b.a.fail_after = allowed;
    if (b.connect(o) == DbStatus::Ok) {
      const DbParam params[] = {DbParam::from_text("t")};
      DbResultList all(b.a);
      DbObjectList list(b.a);
      const DbStatus first = b.db->execute_all("x", &all);
      const DbStatus second = first == DbStatus::Ok ? b.db->execute("y = ?", ArrayView<const DbParam>(params), &b.rows) : first;
      finished = second == DbStatus::Ok && b.db->list_objects(DbObjectKind::Table, DbScope{"shop", "dbo", ""}, &list) == DbStatus::Ok;
      if (first != DbStatus::Ok) CHECK(first == DbStatus::OutOfMemory || first == DbStatus::Closed);
    }
    b.a.fail_after = -1;
    b.rows.reset();
    b.db.reset();
    if (finished) CHECK(allowed > 20);
  }
  CHECK(finished);
}

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_text();
  test_floats();
  test_login();
  test_encryption();
  test_strict();
  test_instances();
  test_windows_login();
  test_routing();
  test_types();
  test_batches();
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
  printf("SqlServerTest passed\n");
  return 0;
}
