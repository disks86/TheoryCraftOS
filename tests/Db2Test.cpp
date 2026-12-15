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

// Host-side tests of the Db2 driver against a pretend server written from the DRDA standard (tests/FakeDb2.hpp): every way to log in with the password that
// comes out of it, every type of column in every form and in both byte orders, rows and large objects cut into blocks, parameters, several results, procedures,
// errors and their texts, warnings, transactions, limits, cancelling and running out of time, the packages that other Db2s miss, the catalog and the statements
// made from it; then answers cut short at every byte, split at every byte and with every bit flipped. Where real servers and clients have left bytes behind
// (keys, SQLCAs, descriptions of columns), those are used as they are.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include "Database/DatabaseManager.hpp"
#include "Database/Db2/Db2Connection.hpp"
#include "Database/Db2/Db2Driver.hpp"
#include "Database/Db2/Db2Messages.hpp"
#include "Database/Db2/DrdaSecurity.hpp"
#include "Stream/StreamBase.hpp"
#include "FakeDb2.hpp"

using namespace database;
using database::db2::Db2Driver;
using fakedb2::Answer;
using fakedb2::Bytes;
using fakedb2::Column;
using fakedb2::FakeDb2;
using fakedb2::Value;
using fakedb2::be;
using fakedb2::ebcdic;
using fakedb2::hex;
using fakedb2::le;
using fakedb2::null;
using fakedb2::raw;
using fakedb2::text;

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

// 0, 1, 2, ...: the same every time.
struct CountingRandom final : crypto::IRandom {
  uint8_t next = 0;
  bool works = true;
  bool fill(ByteView out) override {
    for (uint64_t i = 0; i < out.size(); ++i) out[i] = next++;
    return works;
  }
};
struct ZeroRandom final : crypto::IRandom {
  bool fill(ByteView out) override { out.fill(0); return true; }
};

static std::string str(StringView v) { return std::string(v.data() ? v.data() : "", v.size()); }
static ConstByteView view(const Bytes& b) { return ConstByteView(reinterpret_cast<const uint8_t*>(b.data()), b.size()); }
static Bytes bytes_of(ConstByteView v) { return Bytes(reinterpret_cast<const char*>(v.data()), v.size()); }
static bool has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

// The client's end of a connection to the pretend server.
struct FakeStream final : stream::StreamBase {
  FakeStream(FakeDb2* s, size_t most) : server(s), session(s->connect()), piece(most) {}
  bool can_read() const override { return !closed_; }
  bool can_write() const override { return !closed_; }
  bool can_timeout() const override { return true; }
  stream::StreamStatus read(ByteView buffer, uint64_t* count) override {
    *count = 0;
    if (closed_) return stream::StreamStatus::Closed;
    if (position >= session->out.size()) {
      if (server->dropped) return stream::StreamStatus::Ok;   // the end of the connection
      if (server->on_wait) server->on_wait();
      if (position >= session->out.size()) return stream::StreamStatus::TimedOut;
    }
    const size_t n = std::min({size_t(buffer.size()), session->out.size() - position, piece});
    memcpy(buffer.data(), session->out.data() + position, n);
    position += n;
    *count = n;
    return stream::StreamStatus::Ok;
  }
  stream::StreamStatus write(ConstByteView data) override {
    if (closed_) return stream::StreamStatus::Closed;
    session->feed(data.data(), data.size());
    return stream::StreamStatus::Ok;
  }
  stream::StreamStatus set_read_timeout(uint32_t) override { return stream::StreamStatus::Ok; }
  stream::StreamStatus set_write_timeout(uint32_t) override { return stream::StreamStatus::Ok; }
  FakeDb2* server;
  fakedb2::Session* session;
  size_t position = 0, piece;
};

struct FakeTransport final : IDatabaseTransport {
  FakeTransport(allocators::IAllocator& a, FakeDb2& s) : allocator(&a), server(&s) {}
  allocators::IAllocator* allocator;
  FakeDb2* server;
  std::vector<std::string> opened;
  int tls_starts = 0;
  int refuse_from = 1000;     // the first connection that is refused
  TlsFraming framing = TlsFraming::None;
  DbStatus tls_status = DbStatus::Ok;
  size_t piece = ~size_t{0};
  DbStatus open(const Endpoint& e, const TlsProbe* probe, UniquePointer<stream::IStream>* out, bool* encrypted, DbError* error) override {
    opened.push_back(str(e.host) + ":" + std::to_string(e.port));
    CHECK(!probe);
    *encrypted = false;
    if (int(opened.size()) > refuse_from || str(e.host) != "db.test") {
      if (error) error->set(DbStatus::ConnectFailed, "nobody there");
      return DbStatus::ConnectFailed;
    }
    *out = UniquePointer<stream::IStream>(UniquePointer<FakeStream>::make(*allocator, server, piece));
    return *out ? DbStatus::Ok : DbStatus::OutOfMemory;
  }
  DbStatus start_tls(const Endpoint&, TlsFraming f, UniquePointer<stream::IStream>* stream, DbError* error) override {
    ++tls_starts;
    framing = f;
    if (tls_status != DbStatus::Ok) {
      (*stream)->close();
      if (error) error->set(tls_status, "the handshake failed");
    }
    return tls_status;
  }
};

static ConnectionOptions options(TestAllocator& a) {
  ConnectionOptions o(a);
  o.driver.assign("db2");
  o.host.assign("db.test");
  o.user.assign("db2inst1");
  o.password.assign("s3cr\xC3\xA9t");
  o.database.assign("sample");
  return o;
}

// A connection to a pretend server, with everything that takes.
struct Bench {
  TestAllocator a;
  CountingRandom random;
  FakeDb2 server;
  FakeTransport transport{a, server};
  Db2Driver driver{a, &random};
  UniquePointer<IConnection> db;
  DbError error{a};
  UniquePointer<IResultSet> rows;
  DbResultList all{a};
  ~Bench() {
    for (const std::string& c : server.complaints) printf("FAILED: the server complains: %s\n", c.c_str()), ++g_failed;
  }
  DbStatus connect(const ConnectionOptions& o) { return driver.connect(o, transport, &db, &error); }
  DbStatus connect() { return connect(options(a)); }
  DbStatus run(const char* sql, std::vector<DbParam> params = {}) { return db->execute(sql, ArrayView<const DbParam>(params.data(), params.size()), &rows); }
  DbStatus run_all(const char* sql) {
    all.clear();
    return db->execute_all(sql, &all);
  }
  std::string cell(uint64_t r, uint32_t c) { return rows && r < rows->row_count() ? str(rows->text(r, c)) : "(no rows)"; }
  std::string message() { return str(db->last_error().message.view()); }
  std::string sqlstate() { return str(db->last_error().sqlstate.view()); }
  std::string said() { return str(error.message.view()); }
  std::string logged() {
    std::string s;
    for (const Bytes& l : server.log) s += (s.empty() ? "" : "|") + l;
    server.log.clear();
    return s;
  }
};

static Column varchar(const char* name, int size = 100) { return {name, 449, 0x3F, uint16_t(size), uint64_t(size)}; }
static Column integer(const char* name) { return {name, 497, 0x03, 4, 4, 0, 0, 0}; }
static Answer table(std::vector<Column> columns, std::vector<std::vector<Value>> rows) {
  Answer a;
  a.columns = columns, a.rows = rows;
  return a;
}
static Answer changed(int rows) {
  Answer a;
  a.result.rows = rows;
  return a;
}
static Answer failed(int code, const char* state, const Bytes& tokens, bool at_prepare = false) {
  Answer a;
  (at_prepare ? a.prepare : a.result) = fakedb2::Ca(code, state, tokens);
  return a;
}
// A table of text, NULL where there is a nullptr.
static Answer texts(std::vector<const char*> names, std::vector<std::vector<const char*>> rows) {
  Answer a;
  for (const char* n : names) a.columns.push_back(varchar(n, 1000));
  for (const auto& r : rows) {
    a.rows.emplace_back();
    for (const char* t : r) a.rows.back().push_back(t ? text(t) : null());
  }
  return a;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

static void test_text() {
  using namespace db2;
  TestAllocator a;
  {
    const auto translated = [&](const char* sql, const char* expected, uint32_t markers) {
      String out(a);
      uint32_t count = 99;
      const bool ok = translate_markers(sql, &out, &count) && str(out.view()) == expected && count == markers;
      if (!ok) printf("   \"%s\" became \"%s\" with %u markers\n", sql, out.c_str(), count);
      return ok;
    };
    CHECK(translated("a = ? AND b=?", "a = ? AND b=?", 2) && translated("'is it?', \"hm?\", ?", "'is it?', \"hm?\", ?", 1) && translated("'it''s ?', ?", "'it''s ?', ?", 1));
    CHECK(translated("1 -- why?\n, ?", "1 -- why?\n, ?", 1) && translated("/* a /* nested ? */ ? */ ?", "/* a /* nested ? */ ? */ ?", 1) && translated("a ?? b, ?", "a ? b, ?", 1));
    CHECK(translated("'?\?'", "'?\?'", 0) && translated("", "", 0) && translated("'open ?", "'open ?", 0) && translated("???", "??", 1));
    const auto named = [&](const char* sql, const char* expected) {
      String s(a);
      const bool ok = append_statement_name(&s, sql) && str(s.view()) == expected;
      if (!ok) printf("   \"%s\" is called \"%s\"\n", sql, s.c_str());
      return ok;
    };
    CHECK(named("create table x (a int)", "CREATE TABLE") && named("-- c\n select 1", "SELECT") && named("values 1", "VALUES") && named("call p(1)", "CALL") && named("(select 1)", "SELECT"));
    ByteBuffer e(a);
    CHECK(append_ebcdic(&e, "Ab1 ~|\xC3\xA9") && bytes_of(e.view()) == ebcdic("Ab1 ~|\xC3\xA9"));
    e.clear();
    for (int c = 32; c < 127; ++c) CHECK(append_ebcdic(&e, StringView(reinterpret_cast<const char*>(&c), 1)));
    Bytes all;
    for (int c = 32; c < 127; ++c) all += char(c);
    CHECK(bytes_of(e.view()) == ebcdic(all));
    const auto decoded = [&](uint32_t ccsid, const char* bytes, bool wide = false) {
      String s(a);
      const Bytes b = hex(bytes);
      CHECK(append_text(&s, ccsid, view(b), wide));
      return str(s.view());
    };
    CHECK(decoded(1208, "41 C3A9 FF") == "A\xC3\xA9\xEF\xBF\xBD" && decoded(500, "C1 51 40") == "A\xC3\xA9 " && decoded(37, "C1 51 4A") == "A\xC3\xA9\xC2\xA2" && decoded(819, "41 E9") == "A\xC3\xA9");
    CHECK(decoded(1252, "80") == "\xE2\x82\xAC" && decoded(1200, "0041 20AC D83DDE00", true) == "A\xE2\x82\xAC\xF0\x9F\x98\x80" && decoded(1208, "") == "");
  }
  CHECK(a.live == 0);
}

// What known keys and passwords become. (Recorded by other clients of the protocol.)
static void test_keys() {
  using namespace db2;
  TestAllocator a;
  {
    KeyExchange known;
    CountingRandom counting;
    ZeroRandom zero;
    CHECK(known.start(Encryption::Des, zero) && bytes_of(known.public_key()) == hex("2be2e3ebeed26cdf9f0543b8b471390a3ec4a4d5fe3265e3333ce57365dde634"));
    CHECK(known.start(Encryption::Des, counting) && bytes_of(known.public_key()) == hex("144eabbd93f2b7a1b961cd058e390dd9883c9bc4e4b669685603e79bf0fe3a78"));
    // The pretend server's arithmetic, against the same.
    const fakedb2::Group& des = fakedb2::group(false);
    CHECK(fakedb2::power(des.generator, hex("02"), des.prime) == hex("2be2e3ebeed26cdf9f0543b8b471390a3ec4a4d5fe3265e3333ce57365dde634"));
    CHECK(fakedb2::power(des.generator, hex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"), des.prime) == hex("144eabbd93f2b7a1b961cd058e390dd9883c9bc4e4b669685603e79bf0fe3a78"));
    const Bytes shared = hex("73d52e0f878d6e6c5361f9f6ef31d8796161cef670be34d9345bffce7cf5ad81608d642b93b26eca6b86787cf156dc6d011b04ab17f803545f3fbd655e4470cb");
    const Bytes token = hex("632c09324e3b451c622865a8a1897070f26cc3d3920560ae862a6d9a733ee1f17ec53d148202264972b41632cf4a05165d26437182236438289923c557050eae");
    CHECK(fakedb2::decrypt(true, shared, token.substr(24, 16), hex("b7e8bb87c141d97d93a1f7e60c61c50c")) == "password");
    // Keys that no honest server sends.
    for (const bool aes : {false, true}) {
      const fakedb2::Group& g = fakedb2::group(aes);
      const size_t size = g.prime.size();
      CHECK(known.start(aes ? Encryption::Aes : Encryption::Des, counting));
      Bytes minus_one = g.prime;
      minus_one.back() = char(minus_one.back() - 1);
      for (const Bytes& bad : {Bytes(size, '\0'), Bytes(size - 1, '\0') + '\1', g.prime, Bytes(size, '\xFF'), Bytes(), g.generator.substr(1), g.generator + g.generator}) CHECK(!known.finish(view(bad)));
      (void)known.finish(view(minus_one));
      CHECK(known.finish(view(g.generator)));
      ByteBuffer out(a);
      CHECK(known.encrypt(StringView("12345678").bytes(), nullptr, &out) && out.size() == 16);   // (a whole block of padding, or half of one)
    }
  }
  CHECK(a.live == 0);
}

static void test_numbers() {
  using namespace db2;
  TestAllocator a;
  {
    const auto packed = [&](const char* bytes, uint32_t scale) {
      String s(a);
      const Bytes b = hex(bytes);
      const ValueText v = append_packed(&s, view(b), scale);
      return v == ValueText::Ok ? str(s.view()) : "(bad)";
    };
    CHECK(packed("12 34 5C", 2) == "123.45" && packed("00 05 0D", 2) == "-0.50" && packed("00 00 5F", 5) == "0.00005" && packed("0C", 0) == "0" && packed("12 3D", 0) == "-123" && packed("00 0D", 1) == "0.0");
    CHECK(packed("1A 3C", 0) == "(bad)" && packed("12 31", 0) == "(bad)" && packed("", 0) == "(bad)");
    const auto zoned = [&](const char* bytes, uint32_t scale) {
      String s(a);
      const Bytes b = hex(bytes);
      return append_zoned(&s, view(b), scale) == ValueText::Ok ? str(s.view()) : "(bad)";
    };
    CHECK(zoned("F1 F2 C3", 1) == "12.3" && zoned("F1 F2 D3", 2) == "-1.23" && zoned("31 32 33", 0) == "123" && zoned("31 32 73", 0) == "-123");
    // From the specification of decimal arithmetic's own test cases.
    const auto decimal = [&](const char* bytes) {
      String s(a);
      const Bytes b = hex(bytes);
      return append_decfloat(&s, view(b)) == ValueText::Ok ? str(s.view()) : "(bad)";
    };
    CHECK(decimal("A2300000000003D0") == "-7.50" && decimal("2238000000000000") == "0" && decimal("2238000000000001") == "1" && decimal("6E38FF3FCFF3FCFF") == "9999999999999999");
    CHECK(decimal("77FCFF3FCFF3FCFF") == "9.999999999999999E+384" && decimal("0000000000000001") == "1E-398" && decimal("7800000000000000") == "Infinity" && decimal("F800000000000000") == "-Infinity");
    CHECK(decimal("7C00000000000000") == "NaN" && decimal("263934B9C1E28E56") == "1234567890123456" && decimal("22080000000000000000000000000001") == "1" && decimal("A20780000000000000000000000003D0") == "-7.50");
    CHECK(decimal("77FFCFF3FCFF3FCFF3FCFF3FCFF3FCFF") == "9.999999999999999999999999999999999E+6144" && decimal("2608134B9C1E28E56F3C127177823534") == "1234567890123456789012345678901234");
    CHECK(double_from_hex_float(0x4110000000000000) == __builtin_bit_cast(uint64_t, 1.0) && double_from_hex_float(0xC276A00000000000) == __builtin_bit_cast(uint64_t, -118.625));
    CHECK(double_from_hex_float(0) == 0 && double_from_hex_float(0x7FFFFFFFFFFFFFFF) == __builtin_bit_cast(uint64_t, 0x1p252));
    CHECK(double_from_quad(0x3FFF000000000000, 0) == __builtin_bit_cast(uint64_t, 1.0) && double_from_quad(0xC000000000000000, 0) == __builtin_bit_cast(uint64_t, -2.0));
  }
  CHECK(a.live == 0);
}

// An SQLCA and an SQLDA as real servers have sent them.
static void test_answers() {
  using namespace db2;
  TestAllocator a;
  {
    ServerTypes little;
    Bytes b = Bytes(1, '\0') + le(uint32_t(-204), 4) + "42704" + "SQL12015" + Bytes(1, '\0') + Bytes(24, '\0') + Bytes(11, '\0') + be(0, 2) + be(0, 2) + be(10, 2) + "DB2INST1.T" + '\xFF';
    SqlCa ca(a);
    ServerReader in(view(b), little);
    CHECK(read_sqlca(in, 11, &ca) == Parsed::Ok && in.at_end() && ca.code == -204 && str(ca.sqlstate()) == "42704" && str(ca.tokens.view()) == "DB2INST1.T");
    String message(a);
    CHECK(append_message(&message, ca) && str(message.view()) == "SQL0204N  \"DB2INST1.T\" is an undefined name.");
    ServerTypes big;
    CHECK(big.set_name(view(ebcdic("QTDSQL400"))) && !big.little_endian && !big.hex_float && big.single == 500);
    b = Bytes(1, '\0') + be(uint32_t(-104), 4) + ebcdic("42601") + ebcdic("QSQLPRSE") + Bytes(1, '\0') + Bytes(24, '\0') + Bytes(11, '\x40') + be(0, 2) + be(0, 2) + be(11, 2) + ebcdic("NOBIND") + '\xFF' + ebcdic("BIND") + '\xFF';
    ServerReader again(view(b), big);
    CHECK(read_sqlca(again, 9, &ca) == Parsed::Ok && again.at_end() && ca.code == -104 && str(ca.sqlstate()) == "42601" && str(ca.tokens.view()) == "NOBIND\x1F" "BIND");
    CHECK(!ServerTypes().set_name(StringView("QTDSQLVAX").bytes()) && !ServerTypes().set_name(StringView("QTDSQLX86QTDSQLX86").bytes()));
    // The one column of "SELECT name": as Db2 for Linux describes it.
    static const uint8_t kColumn[] = {0, 0, 0, 0, 50, 0, 0, 0, 0, 0, 0, 0, 0xC1, 0x01, 0x04, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 8, 0, 0, 0, 0, 0, 4, 'N', 'A', 'M', 'E', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0xFF};
    b = hex("FF FF 01 00") + Bytes(reinterpret_cast<const char*>(kColumn), sizeof kColumn);
    SqlDaShape shape;
    List<SqlColumn> columns(a);
    CHECK(read_sqlda(a, view(b), little, 11, true, &ca, &shape, &columns) == Parsed::Ok && columns.count() == 1 && columns[0].name.equals("NAME") && columns[0].type == 448 && columns[0].length == 50);
    CHECK(columns[0].nullable && !columns[0].bit_data && shape.extent == 10 && shape.trailing);
    // One that nothing is known about: how many there are, at least.
    b = hex("FF FF 02 00") + Bytes(60, '\x11');
    CHECK(read_sqlda(a, view(b), little, 11, true, &ca, &shape, &columns) == Parsed::Short && columns.count() == 2 && columns[0].name.empty());
  }
  CHECK(a.live == 0);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

static void test_login() {
  {
    Bench b;
    ConnectionOptions o = options(b.a);
    o.application_name.assign("billing");
    CHECK(b.connect(o) == DbStatus::Ok && b.db && b.db->is_open() && !b.db->encrypted() && b.db->last_error().status == DbStatus::Ok);
    CHECK(str(b.db->server_version()) == "11.5.8" && b.db->dialect() == SqlDialect::Db2 && b.db->can_cancel() && !strcmp(b.db->driver_name(), "db2") && !b.db->in_transaction());
    CHECK(b.server.login["user"] == "db2inst1" && b.server.login["password"] == "s3cr\xC3\xA9t" && b.server.login["database"] == "SAMPLE" && b.server.login["program"] == "billing");
    CHECK(b.server.tried == std::vector<int>({109}) && b.db->messages().empty() && b.transport.opened == std::vector<std::string>({"db.test:50000"}) && b.transport.tls_starts == 0);
    b.server.answers["SELECT 1 FROM SYSIBM.SYSDUMMY1"] = table({integer("1")}, {{raw(le(1, 4))}});
    CHECK(b.db->ping() == DbStatus::Ok);
    b.db->close();
    b.db->close();
    DbObjectList list(b.a);
    String out(b.a);
    CHECK(!b.db->is_open() && b.db->ping() == DbStatus::Closed && b.db->begin() == DbStatus::Closed && b.db->commit() == DbStatus::Closed && b.db->rollback() == DbStatus::Closed);
    CHECK(b.db->list_objects(DbObjectKind::Table, DbScope{"", "S", ""}, &list) == DbStatus::Closed && b.db->object_definition(DbObjectKind::Table, DbScope{"", "S", "T"}, &out) == DbStatus::Closed);
  }
  {   // through the manager, by both names
    Bench b;
    DatabaseManager manager(b.a, &b.transport);
    manager.add_driver(&b.driver);
    CHECK(manager.connect("db2://db2inst1:s3cr%C3%A9t@db.test/SAMPLE", &b.db, &b.error) == DbStatus::Ok && manager.connect("ibmdb2://db2inst1:s3cr%C3%A9t@db.test/sample", &b.db, &b.error) == DbStatus::Ok);
    const DbLoginFields f = b.driver.login_fields();
    CHECK(b.driver.default_port() == 50000 && !strcmp(f.usual_user, "db2inst1") && f.user_required && f.tls && !f.tls_negotiated && f.database && !strcmp(b.driver.display_name(), "IBM Db2"));
    CHECK(b.driver.handles_scheme("db2") && b.driver.handles_scheme("ibmdb2") && !b.driver.handles_scheme("mysql"));
  }
  // Every mechanism, in both codes for names, with the password that the server gets.
  struct Case { std::vector<uint16_t> offered; int level; bool knows_aes, wrong_value; std::vector<int> tried; bool warns; };
  for (const Case& c : std::vector<Case>{
           {{9, 7, 3}, 9, true, false, {109}, false}, {{9, 7, 3}, 7, true, false, {9}, false}, {{9, 3}, 9, false, false, {109, 9}, false}, {{9, 3}, 9, false, true, {109, 9}, false},
           {{7, 3}, 9, true, false, {109, 107}, false}, {{7}, 7, true, false, {9, 7}, false}, {{3}, 9, true, false, {109, 3}, true}, {{3, 4}, 7, true, false, {9, 3}, true}, {{4}, 7, true, false, {9, 4}, false}})
    for (const bool unicode : {true, false}) {
      Bench b;
      b.server.mechanisms = c.offered, b.server.security_level = c.level, b.server.knows_aes = c.knows_aes, b.server.aes_wrong_value = c.wrong_value, b.server.unicode = unicode;
      const DbStatus status = b.connect();
      if (status != DbStatus::Ok) printf("   %s\n", b.said().c_str());
      CHECK(status == DbStatus::Ok && b.server.tried == c.tried && b.server.login["user"] == "db2inst1" && (c.tried.back() == 4 || b.server.login["password"] == "s3cr\xC3\xA9t"));
      if (b.db) CHECK(c.warns == has(str(b.db->messages()), "was sent as it is"));
      if (b.db) CHECK(b.run("COMMIT") == DbStatus::Ok && b.run("x") == DbStatus::Server && has(b.message(), "SQL0204N"));
    }
  for (const std::vector<uint16_t>& offered : {std::vector<uint16_t>{11}, {15, 18}, {}}) {
    Bench b;
    b.server.mechanisms = offered;
    CHECK(b.connect() == DbStatus::NotSupported && !b.db && has(b.said(), offered.empty() ? "does not offer any way" : offered[0] == 11 ? "Kerberos" : "TLS client certificates"));
  }
  {   // long passwords, to the end of a block and beyond
    for (const size_t size : {0, 1, 7, 8, 15, 16, 17, 100, 255}) {
      for (const std::vector<uint16_t>& offered : {std::vector<uint16_t>{9}, {7}}) {
        Bench b;
        b.server.mechanisms = offered;
        b.server.password = Bytes(size, 'x');
        ConnectionOptions o = options(b.a);
        o.password.assign(StringView(b.server.password.data(), size));
        CHECK(b.connect(o) == DbStatus::Ok);
      }
    }
  }
  {   // refused
    Bench b;
    ConnectionOptions o = options(b.a);
    o.password.assign("nope");
    CHECK(b.connect(o) == DbStatus::AuthFailed && !b.db && b.error.status == DbStatus::AuthFailed && b.said() == "the password is wrong" && has(str(b.error.detail.view()), "SECCHKCD 15"));
    o.user.assign("nobody");
    CHECK(b.connect(o) == DbStatus::AuthFailed && has(b.said(), "the user does not exist"));
    b.server.check_code = 0x0E;
    CHECK(b.connect() == DbStatus::AuthFailed && has(b.said(), "expired"));
    b.server.check_code = 0x77;
    CHECK(b.connect() == DbStatus::AuthFailed && !b.said().empty());
  }
  for (const bool at_once : {false, true}) {
    Bench b;
    b.server.unknown_at_once = at_once;
    ConnectionOptions o = options(b.a);
    o.database.assign("nowhere");
    CHECK(b.connect(o) == DbStatus::InvalidArgument && b.said() == "the server has no database \"NOWHERE\"" && !b.db);
  }
  for (const bool little : {true, false}) {   // the same as an SQLCA, before the server has said how it writes numbers
    Bench b;
    b.server.little = little;
    b.server.database_error = b.server.ca(fakedb2::Ca(-30061, "08004", "SAMPLE"));
    CHECK(b.connect() == DbStatus::InvalidArgument && str(b.error.sqlstate.view()) == "08004" && has(b.said(), "SQL30061N") && !b.db);
    b.server.database_error = b.server.ca(fakedb2::Ca(-1060, "08004", "DB2INST1"));
    CHECK(b.connect() == DbStatus::AuthFailed && has(b.said(), "SQL1060N"));
    b.server.database_error = b.server.ca(fakedb2::Ca(-1032, "57019", ""));
    CHECK(b.connect() == DbStatus::Server);
  }
  {   // TLS: only when it is required, from the first byte
    Bench b;
    ConnectionOptions o = options(b.a);
    o.tls = TlsMode::Require;
    b.server.mechanisms = {3};
    CHECK(b.connect(o) == DbStatus::Ok && b.db->encrypted() && b.transport.tls_starts == 1 && b.transport.framing == TlsFraming::None && b.db->messages().empty());
    b.transport.tls_status = DbStatus::TlsFailed;
    CHECK(b.connect(o) == DbStatus::TlsFailed && b.said() == "the handshake failed");
    o.tls = TlsMode::Prefer;
    CHECK(b.connect(o) == DbStatus::Ok && !b.db->encrypted());
  }
  {   // what is missing
    Bench b;
    ConnectionOptions o = options(b.a);
    o.database.clear();
    CHECK(b.connect(o) == DbStatus::InvalidArgument && has(b.said(), "name of a database"));
    o = options(b.a), o.user.clear();
    CHECK(b.connect(o) == DbStatus::InvalidArgument && has(b.said(), "user name"));
    o = options(b.a), o.host.clear();
    CHECK(b.connect(o) == DbStatus::InvalidArgument);
    o = options(b.a), o.host.assign("other.test");
    CHECK(b.connect(o) == DbStatus::ConnectFailed);
    Db2Driver without(b.a, nullptr);
    CHECK(without.connect(options(b.a), b.transport, &b.db, &b.error) == DbStatus::NotSupported && has(b.said(), "random"));
    b.random.works = false;
    CHECK(b.connect() == DbStatus::NotSupported);
    b.random.works = true;
    b.server.types_name = "QTDSQLVAX";
    CHECK(b.connect() == DbStatus::NotSupported);
  }
  {   // a server that does not speak, and one that hangs up
    Bench b;
    b.server.silent = true;
    CHECK(b.connect() == DbStatus::Timeout && !b.db);
    b.server.dropped = true;
    CHECK(b.connect() == DbStatus::ConnectionLost && !b.db);
  }
  // The others that speak this: what they call themselves, and how they write.
  struct Other { const char *product, *server_class, *types, *version; bool little, hex_float, unicode; uint16_t single; };
  for (const Other& other : {Other{"DSN13015", "QDB2", "QTDSQL370", "13.1.5", false, true, true, 500}, Other{"QSQ07050", "QAS", "QTDSQL400", "7.5.0", false, false, true, 37}, Other{"SQL09070", "QDB2/AIX64", "QTDSQLASC", "9.7.0", false, false, false, 1208},
                             Other{"CSS10150", "Apache Derby", "QTDSQLASC", "10.15.0", false, false, true, 1208}}) {
    Bench b;
    b.server.product = other.product, b.server.server_class = other.server_class, b.server.types_name = other.types, b.server.little = other.little, b.server.hex_float = other.hex_float;
    b.server.unicode = other.unicode, b.server.single = other.single, b.server.repeats_types = true;
    const bool derby = !strcmp(other.server_class, "Apache Derby");
    if (derby) b.server.database = "sample", b.server.sql_level = 7, b.server.mechanisms = {3, 4}, b.server.token.clear();   // (its names are not in capitals)
    CHECK(b.connect() == DbStatus::Ok && str(b.db->server_version()) == other.version);
    if (!b.db) continue;
    Column name = varchar("NAME");
    name.ccsid = other.single;
    name.type = 0x33;
    b.server.answers["q"] = table({name, {"N", 497, 0x03, 4, 4, 0, 0, 0}}, {{text(b.server.plain("Anna")), raw(be(7, 4))}, {null(), raw(be(uint32_t(-7), 4))}});
    CHECK(b.run("q") == DbStatus::Ok && b.rows->row_count() == 2 && b.cell(0, 0) == "Anna" && b.cell(1, 1) == "-7" && b.rows->is_null(1, 0) && str(b.rows->column_name(0)) == "NAME");
    if (!b.rows || b.cell(0, 0) != "Anna" || str(b.rows->column_name(0)) != "NAME") printf("   %s: %s %s %s\n", other.product, b.message().c_str(), b.cell(0, 0).c_str(), b.rows ? str(b.rows->column_name(0)).c_str() : "");
    b.server.answers["bad"] = failed(-803, "23505", "1\xFFS.T");
    CHECK(b.run("bad") == DbStatus::Server && b.sqlstate() == "23505" && has(b.message(), "\"S.T\""));
    DbObjectList list(b.a);
    if (strncmp(other.product, "SQL", 3)) CHECK(b.db->list_objects(DbObjectKind::Table, DbScope{"", "S", ""}, &list) == DbStatus::NotSupported && has(b.message(), "Linux, UNIX and Windows"));
  }
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

struct TypeCase {
  const char* what;
  Column column;       // (its type: the one that can be NULL)
  Value value;
  std::string text;
  DbType kind;
};

static std::vector<TypeCase> type_cases(bool little, bool hex_float) {
  const auto n = [&](uint64_t v, int size) { return raw(little ? le(v, size) : be(v, size)); };
  const auto real = [&](double v) { return n(__builtin_bit_cast(uint64_t, v), 8); };
  const auto single = [&](float v) { return n(__builtin_bit_cast(uint32_t, v), 4); };
  const auto object = [](const Bytes& content) { Value v; v.bytes = hex("02") + be(content.size(), 8), v.object = content, v.external = true; return v; };
  const auto inside = [](const Bytes& content) { return raw(hex("01") + be(content.size(), 8) + content); };
  const auto short_length = [](const Bytes& content) { Value v; v.bytes = be(content.size(), 4), v.object = content, v.external = true; return v; };
  Bytes big;
  for (int i = 0; i < 70000; ++i) big += char('a' + i % 26);
  std::vector<TypeCase> cases = {
      {"smallint", {"A", 501, 0x05, 2, 2, 0, 0, 0}, n(uint16_t(-32768), 2), "-32768", DbType::Integer},
      {"integer", {"A", 497, 0x03, 4, 4, 0, 0, 0}, n(uint32_t(-42), 4), "-42", DbType::Integer},
      {"bigint", {"A", 493, 0x17, 8, 8, 0, 0, 0}, n(0x8000000000000000ull, 8), "-9223372036854775808", DbType::Integer},
      {"boolean", {"A", 2437, 0xBF, 1, 1, 0, 0, 0}, raw(hex("01")), "true", DbType::Boolean},
      {"boolean, two bytes", {"A", 2437, 0xBF, 2, 1, 0, 0, 0}, n(0, 2), "false", DbType::Boolean},
      {"decimal", {"A", 485, 0x0F, 0x0502, 0x0502, 5, 2, 0}, raw(hex("12 34 5D")), "-123.45", DbType::Decimal},
      {"decimal(31,0)", {"A", 485, 0x0F, 0x1F00, 0x1F00, 31, 0, 0}, raw(hex("12 34 56 78 90 12 34 56 78 90 12 34 56 78 90 1C")), "1234567890123456789012345678901", DbType::Decimal},
      {"decimal, even", {"A", 485, 0x0F, 0x0402, 0x0402, 4, 2, 0}, raw(hex("00 12 3C")), "1.23", DbType::Decimal},
      {"numeric", {"A", 505, 0x11, 0x0301, 0x0301, 3, 1, 0}, raw(hex("F1 F2 C3")), "12.3", DbType::Decimal},
      {"decfloat(16)", {"A", 997, 0xBB, 8, 8, 0, 0, 0}, raw(hex("A2300000000003D0")), "-7.50", DbType::Decimal},
      {"decfloat(34)", {"A", 997, 0xBB, 16, 16, 0, 0, 0}, raw(hex("22080000000000000000000000000001")), "1", DbType::Decimal},
      {"char", {"A", 453, 0x3D, 5, 5}, raw("ab   "), "ab   ", DbType::Text},
      {"varchar", {"A", 449, 0x3F, 20, 20}, text("caf\xC3\xA9"), "caf\xC3\xA9", DbType::Text},
      {"varchar, empty", {"A", 449, 0x3F, 20, 20}, text(""), "", DbType::Text},
      {"long varchar", {"A", 457, 0x41, 32700, 32700}, text("long"), "long", DbType::Text},
      {"varchar of single bytes", {"A", 449, 0x33, 20, 20}, text("x"), "x", DbType::Text},
      {"char, with its own code", {"A", 453, 0x31, 2, 2, 0, 0, 1252, 1252}, raw("\x80" "A"), "\xE2\x82\xAC" "A", DbType::Text},
      {"graphic", {"A", 469, 0x37, 2, 2, 0, 0, 1200}, raw(hex("0041 20AC")), "A\xE2\x82\xAC", DbType::Text},
      {"vargraphic", {"A", 465, 0x39, 20, 20, 0, 0, 1200}, fakedb2::wide_text(hex("D83D DE00")), "\xF0\x9F\x98\x80", DbType::Text},
      {"char for bit data", {"A", 453, 0x27, 3, 3, 0, 0, 0}, raw(hex("00 FF 10")), "\\x00ff10", DbType::Bytes},
      {"varchar for bit data", {"A", 449, 0x29, 10, 10, 0, 0, 0}, text(hex("DEAD")), "\\xdead", DbType::Bytes},
      {"binary", {"A", 913, 0xC1, 2, 2, 0, 0, 0}, raw(hex("BEEF")), "\\xbeef", DbType::Bytes},
      {"varbinary", {"A", 909, 0xC3, 10, 10, 0, 0, 0}, text(""), "\\x", DbType::Bytes},
      {"rowid", {"A", 905, 0x1F, 40, 40, 0, 0, 0}, text(hex("0102")), "\\x0102", DbType::Bytes},
      {"date", {"A", 385, 0x21, 10, 10}, raw("2026-12-14"), "2026-12-14", DbType::Date},
      {"date, American", {"A", 385, 0x21, 10, 10}, raw("12/14/2026"), "2026-12-14", DbType::Date},
      {"date, European", {"A", 385, 0x21, 10, 10}, raw("14.12.2026"), "2026-12-14", DbType::Date},
      {"date, in EBCDIC", {"A", 385, 0x21, 10, 10}, raw(ebcdic("2026-12-14")), "2026-12-14", DbType::Date},
      {"time", {"A", 389, 0x23, 8, 8}, raw("17.34.44"), "17:34:44", DbType::Time},
      {"time, American", {"A", 389, 0x23, 8, 8}, raw("12:05 AM"), "00:05:00", DbType::Time},
      {"time, in the evening", {"A", 389, 0x23, 8, 8}, raw("05:34 PM"), "17:34:00", DbType::Time},
      {"timestamp", {"A", 393, 0x25, 26, 26}, raw("2026-12-14-17.34.44.123456"), "2026-12-14 17:34:44.123456", DbType::Timestamp},
      {"timestamp(0)", {"A", 393, 0x25, 19, 19}, raw("2026-12-14-17.34.44"), "2026-12-14 17:34:44", DbType::Timestamp},
      {"timestamp(12), in EBCDIC", {"A", 393, 0x25, 32, 32}, raw(ebcdic("2026-12-14-17.34.44.123456789012")), "2026-12-14 17:34:44.123456789012", DbType::Timestamp},
      {"timestamp with time zone", {"A", 2449, 0x25, 32, 32}, raw("2026-12-14-17.34.44.123456+02:00"), "2026-12-14 17:34:44.123456+02:00", DbType::Timestamp},
      {"clob", {"A", 409, 0xCF, 0x8009, 1048576}, object("a large text"), "a large text", DbType::Text},
      {"clob, inside", {"A", 409, 0xCF, 0x8009, 1048576}, inside("inside"), "inside", DbType::Text},
      {"clob, empty", {"A", 409, 0xCF, 0x8009, 1048576}, raw(hex("02") + be(0, 8)), "", DbType::Text},
      {"clob, the old way", {"A", 409, 0xCF, 0x8004, 1048576}, short_length("older"), "older", DbType::Text},
      {"clob, big", {"A", 409, 0xCF, 0x8009, 1048576}, object(big), big, DbType::Text},
      {"blob", {"A", 405, 0xC9, 0x8009, 1048576, 0, 0, 0}, object(hex("00 01 FF")), "\\x0001ff", DbType::Bytes},
      {"blob, inside", {"A", 405, 0xC9, 0x8009, 1048576, 0, 0, 0}, inside(hex("CAFE")), "\\xcafe", DbType::Bytes},
      {"dbclob", {"A", 413, 0xCD, 0x8009, 1048576, 0, 0, 1200}, object(hex("0041 20AC")), "A\xE2\x82\xAC", DbType::Text},
      {"xml", {"A", 989, 0xC7, 0x8009, 0}, object("<a>1</a>"), "<a>1</a>", DbType::Text},
      {"datalink", {"A", 397, 0x4D, 100, 100}, text("http://x"), "http://x", DbType::Text},
  };
  if (hex_float) {
    cases.push_back({"double, of the old kind", {"A", 481, 0x0B, 8, 8, 0, 0, 0}, raw(hex("C276A00000000000")), "-118.625", DbType::Real});
    cases.push_back({"real, of the old kind", {"A", 481, 0x0D, 4, 4, 0, 0, 0}, raw(hex("41180000")), "1.5", DbType::Real});
  } else {
    cases.push_back({"double", {"A", 481, 0x0B, 8, 8, 0, 0, 0}, real(0.1), "0.1", DbType::Real});
    cases.push_back({"double, large", {"A", 481, 0x0B, 8, 8, 0, 0, 0}, real(1e25), "1E+25", DbType::Real});
    cases.push_back({"real", {"A", 481, 0x0D, 4, 4, 0, 0, 0}, single(0.1f), "0.1", DbType::Real});
  }
  return cases;
}

static Answer all_types(const std::vector<TypeCase>& cases) {
  Answer a;
  a.rows.resize(3);
  for (const TypeCase& c : cases) {
    a.columns.push_back(c.column);
    a.columns.back().name = c.what;
    a.rows[0].push_back(c.value);
    a.rows[1].push_back(null());
    a.rows[2].push_back(c.value);
  }
  return a;
}

static void test_types() {
  for (int form = 0; form < 3; ++form) {
    const bool little = form == 0, hex_float = form == 2;
    Bench b;
    b.server.little = little, b.server.hex_float = hex_float;
    b.server.types_name = little ? "QTDSQLX86" : hex_float ? "QTDSQL370" : "QTDSQLASC";
    CHECK(b.connect() == DbStatus::Ok);
    const std::vector<TypeCase> cases = type_cases(little, hex_float);
    // Each alone, as a column that can be NULL and as one that cannot.
    for (const TypeCase& c : cases)
      for (const bool nullable : {true, false}) {
        TypeCase one = c;
        if (!nullable) one.column.type &= 0xFE, one.column.sqltype &= 0xFFFE;
        Answer answer = table({one.column}, {{one.value}});
        if (nullable) answer.rows.push_back({null()});
        b.server.answers["q"] = answer;
        const DbStatus status = b.run("q");
        const bool right = status == DbStatus::Ok && b.rows->row_count() == answer.rows.size() && b.cell(0, 0) == c.text && b.rows->column_type(0) == c.kind && !b.rows->is_null(0, 0) && (!nullable || b.rows->is_null(1, 0));
        if (!right) printf("   %s (form %d, %d): \"%.60s\", of the type %s; %s\n", c.what, form, nullable, b.cell(0, 0).c_str(), b.rows ? db_type_name(b.rows->column_type(0)) : "", b.message().c_str());
        CHECK(right);
        if (!b.db->is_open()) CHECK(b.connect() == DbStatus::Ok);
      }
    // All in one row, in blocks of every kind of size.
    for (const size_t block : {32000, 1000, 61, 7}) {
      for (const bool ends : {true, false}) {
        Answer answer = all_types(cases);
        answer.block = block, answer.ends = ends, answer.first_blocks = block == 1000 ? 0 : 2;
        b.server.answers["q"] = answer;
        CHECK(b.run("q") == DbStatus::Ok && b.rows->row_count() == 3 && b.rows->column_count() == cases.size());
        if (!b.rows) break;
        for (uint32_t i = 0; i < cases.size(); ++i) CHECK(b.cell(0, i) == cases[i].text && b.rows->is_null(1, i) && b.cell(2, i) == cases[i].text && str(b.rows->column_name(i)) == cases[i].what);
      }
    }
  }
}

// Large objects that are fetched by a reference, and pieces of every size.
static void test_objects() {
  {
    Bench b;
    CHECK(b.connect() == DbStatus::Ok);
    for (int i = 0; i < 4321; ++i) b.server.references_of += char('A' + i % 26);
    const auto reference = [](uint64_t n) { return raw(hex("03") + be(n, 8)); };
    b.server.answers["SELECT r"] = table({{"C", 409, 0xCF, 0x8009, 1 << 30}, integer("N")}, {{reference(1), raw(le(1, 4))}, {null(), raw(le(2, 4))}, {reference(2), raw(le(3, 4))}});
    CHECK(b.run("SELECT r") == DbStatus::Ok && b.rows->row_count() == 3 && b.cell(0, 0) == b.server.references_of && b.rows->is_null(1, 0) && b.cell(2, 0) == b.server.references_of && b.cell(2, 1) == "3");
    CHECK(str(b.rows->command()) == "SELECT 3");
    CHECK(b.logged() == "PREPARE SELECT r|OPEN|MORE|MORE|MORE|MORE|MORE|MORE|MORE|MORE|MORE|MORE|COMMIT");
  }
  for (const size_t segment : {32767, 5000, 20})
    for (const bool to_the_end : {false, true}) {
      Bench b;
      b.server.segment = segment, b.server.by_the_end = to_the_end;
      CHECK(b.connect() == DbStatus::Ok);
      const std::vector<TypeCase> cases = type_cases(true, false);
      b.server.answers["q"] = all_types(cases);
      CHECK(b.run("q") == DbStatus::Ok && b.rows->row_count() == 3);
      for (uint32_t i = 0; i < cases.size(); ++i) CHECK(b.cell(0, i) == cases[i].text);
    }
  {   // a byte at a time
    Bench b;
    b.transport.piece = 1;
    CHECK(b.connect() == DbStatus::Ok);
    const std::vector<TypeCase> cases = type_cases(true, false);
    b.server.answers["q"] = all_types(cases);
    CHECK(b.run("q") == DbStatus::Ok && b.rows->row_count() == 3 && b.cell(2, 0) == "-32768");
  }
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

static void test_statements() {
  Bench b;
  CHECK(b.connect() == DbStatus::Ok);
  b.server.answers["INSERT INTO t VALUES 1"] = changed(1);
  b.server.answers["create table t (a int)"] = changed(0);
  b.server.answers["SELECT a, b FROM t"] = table({integer("A"), varchar("B")}, {{raw(le(1, 4)), text("one")}, {raw(le(2, 4)), null()}});
  b.server.answers["SELECT none"] = table({integer("A")}, {});
  CHECK(b.run("INSERT INTO t VALUES 1") == DbStatus::Ok && b.rows && b.rows->rows_affected() == 1 && str(b.rows->command()) == "INSERT 1" && b.rows->column_count() == 0);
  CHECK(b.logged() == "PREPARE INSERT INTO t VALUES 1|EXECUTE|COMMIT");
  CHECK(b.run("create table t (a int)") == DbStatus::Ok && str(b.rows->command()) == "CREATE TABLE");
  CHECK(b.run("SELECT a, b FROM t") == DbStatus::Ok && b.rows->row_count() == 2 && b.cell(1, 0) == "2" && b.rows->is_null(1, 1) && str(b.rows->command()) == "SELECT 2" && b.rows->find_column("B") == 1);
  CHECK(b.run("SELECT none") == DbStatus::Ok && b.rows->row_count() == 0 && b.rows->column_count() == 1 && str(b.rows->column_name(0)) == "A" && str(b.rows->command()) == "SELECT 0");
  // A script: each result its own, up to the first that fails.
  CHECK(b.run_all("SELECT a, b FROM t; INSERT INTO t VALUES 1;\n-- the end\n") == DbStatus::Ok && b.all.count() == 2 && b.all[0]->row_count() == 2 && b.all[1]->rows_affected() == 1);
  CHECK(b.run_all("INSERT INTO t VALUES 1; nothing; SELECT none") == DbStatus::Server && b.all.count() == 1 && b.sqlstate() == "42704");
  CHECK(b.run("INSERT INTO t VALUES 1; SELECT a, b FROM t") == DbStatus::Ok && b.rows->row_count() == 2);
  CHECK(b.run("") == DbStatus::Ok && !b.rows && b.run(" ; ; ") == DbStatus::Ok);
  // Columns without a name are called by their place, also when the server does not say.
  Column nameless = integer("");
  b.server.answers["VALUES (1, 2)"] = table({nameless, nameless}, {{raw(le(1, 4)), raw(le(2, 4))}});
  CHECK(b.run("VALUES (1, 2)") == DbStatus::Ok && str(b.rows->column_name(1)) == "2" && b.cell(0, 1) == "2" && str(b.rows->command()) == "VALUES 1");
  // Nonsense that does not get to the server.
  b.logged();
  CHECK(b.run("bad \xFF") == DbStatus::InvalidArgument && b.run("SELECT ?") == DbStatus::InvalidArgument && has(b.message(), "1 parameter markers (?) but 0 values") && b.run("a; b", {DbParam::from_int(1)}) == DbStatus::InvalidArgument);
  CHECK(b.run("?", {DbParam::from_text("\xFF")}) == DbStatus::InvalidArgument && b.run("?", {DbParam::from_real(INFINITY)}) == DbStatus::InvalidArgument && b.logged().empty() && b.db->is_open());
  // Types said again before the answers.
  b.server.repeats_types = true;
  CHECK(b.run("SELECT a, b FROM t") == DbStatus::Ok && b.rows->row_count() == 2 && b.run("INSERT INTO t VALUES 1") == DbStatus::Ok);
  // Many columns: more than one group holds.
  Answer wide;
  wide.rows.resize(1);
  for (int i = 0; i < 300; ++i) wide.columns.push_back(integer(("C" + std::to_string(i)).c_str())), wide.rows[0].push_back(raw(le(i, 4)));
  b.server.answers["wide"] = wide;
  CHECK(b.run("wide") == DbStatus::Ok && b.rows->column_count() == 300 && b.cell(0, 299) == "299" && str(b.rows->column_name(299)) == "C299");
}

static void test_parameters() {
  Bench b;
  CHECK(b.connect() == DbStatus::Ok);
  const Bytes big(40000, 'q');
  const uint8_t few[] = {1, 2, 255};
  Answer a = changed(1);
  a.inputs = {integer("A"), {"B", 481, 0x0B, 8, 8, 0, 0, 0}, {"C", 2437, 0xBF, 1, 1, 0, 0, 0}, varchar("D"), {"E", 449, 0x29, 100, 100, 0, 0, 0}, {"F", 485, 0x0F, 0x0502, 0x0502, 5, 2, 0}, {"G", 409, 0xCF, 0x8009, 1000000}, {"H", 405, 0xC9, 0x8009, 100000, 0, 0, 0},
              {"I", 913, 0xC1, 10, 10, 0, 0, 0}};
  b.server.answers["INSERT ?,?,?,?,?,?,?,?,?"] = a;
  const std::vector<DbParam> params = {DbParam::from_int(7), DbParam::from_real(1.0), DbParam::from_bool(true), DbParam::from_text("caf\xC3\xA9"), DbParam::from_bytes(ConstByteView(few)), DbParam::null(),
                                       DbParam::from_text(StringView(big.data(), big.size())), DbParam::from_bytes(ConstByteView(few)), DbParam::from_bytes(ConstByteView(few))};
  CHECK(b.run("INSERT ?,?,?,?,?,?,?,?,?", params) == DbStatus::Ok && b.server.sent.size() == 9);
  if (b.server.sent.size() == 9) {
    const auto& s = b.server.sent;
    CHECK(s[0].type == 0x17 && s[0].bytes == hex("07 00000000000000") && s[1].type == 0x0B && s[1].bytes == hex("000000000000F03F") && s[2].type == 0xBF && s[2].bytes == hex("01"));
    CHECK(s[3].type == 0x3F && s[3].bytes == "caf\xC3\xA9" && s[4].type == 0x29 && s[4].bytes == hex("0102FF") && s[5].null && s[5].type == 0x0F && s[5].length == 0x0502);
    CHECK(s[6].external && s[6].type == 0xCF && s[6].bytes == big && s[7].external && s[7].type == 0xC9 && s[7].bytes == hex("0102FF") && s[8].type == 0xC3 && s[8].bytes == hex("0102FF"));
  }
  // Without a description from the server, and for one without BOOLEAN.
  a.no_input_describe = true;
  b.server.answers["INSERT ?,?,?"] = a;
  CHECK(b.run("INSERT ?,?,?", {DbParam::from_bool(false), DbParam::null(), DbParam::from_text("")}) == DbStatus::Ok && b.server.sent.size() == 3 && b.server.sent[1].null && b.server.sent[2].bytes.empty());
  Bench old;
  old.server.product = "SQL10055";
  CHECK(old.connect() == DbStatus::Ok);
  Answer q = table({integer("A")}, {{raw(le(5, 4))}});
  q.inputs = {{"C", 501, 0x05, 2, 2, 0, 0, 0}};
  old.server.answers["SELECT ?"] = q;
  CHECK(old.run("SELECT ?", {DbParam::from_bool(true)}) == DbStatus::Ok && old.cell(0, 0) == "5" && old.server.sent[0].type == 0x05 && old.server.sent[0].bytes == hex("0100"));
  // So many that their description needs several groups.
  std::vector<DbParam> many;
  std::string spaced = "INSERT ";
  for (int i = 0; i < 200; ++i) spaced += "? ", many.push_back(DbParam::from_int(i));
  b.server.answers[spaced.substr(0, spaced.size() - 1)] = changed(200);
  CHECK(b.run(spaced.c_str(), many) == DbStatus::Ok && b.server.sent.size() == 200 && b.server.sent[199].bytes == le(199, 8));
  // Together longer than one segment, though none is by itself; and a statement that is.
  b.server.answers["INSERT ?, ?, ?"] = changed(1);
  const Bytes half(20000, 'h');
  const DbParam h = DbParam::from_text(StringView(half.data(), half.size()));
  CHECK(b.run("INSERT ?, ?, ?", {h, h, h}) == DbStatus::Ok && b.server.sent.size() == 3 && b.server.sent[2].bytes == half);
  const std::string long_sql = "SELECT '" + std::string(100000, 's') + "', ?";
  b.server.answers[long_sql] = q;
  CHECK(b.run(long_sql.c_str(), {DbParam::from_int(3)}) == DbStatus::Ok && b.cell(0, 0) == "5");
  // "??" goes to the server as one.
  b.server.answers["SELECT a ? b, ?"] = q;
  CHECK(b.run("SELECT a ?? b, ?", {DbParam::from_int(1)}) == DbStatus::Ok);
  // A document for an XML column.
  Answer x = changed(1);
  x.inputs = {{"X", 989, 0xC7, 0x8009, 0}};
  b.server.answers["INSERT ?"] = x;
  CHECK(b.run("INSERT ?", {DbParam::from_text("<a/>")}) == DbStatus::Ok && b.server.sent[0].type == 0xC7 && b.server.sent[0].bytes == "<a/>");
}

static void test_procedures() {
  Bench b;
  CHECK(b.connect() == DbStatus::Ok);
  Answer p;
  p.result.code = 466, p.result.state = "0100C";
  for (int i = 0; i < 3; ++i) {
    Answer r = table({varchar(("R" + std::to_string(i)).c_str())}, {});
    for (int k = 0; k < 40 * i; ++k) r.rows.push_back({text("row " + std::to_string(k))});
    r.block = 100;
    p.results.push_back(r);
  }
  b.server.answers["CALL p()"] = p;
  CHECK(b.run_all("CALL p()") == DbStatus::Ok && b.all.count() == 3 && b.all[0]->row_count() == 0 && b.all[1]->row_count() == 40 && b.all[2]->row_count() == 80 && str(b.all[2]->text(79, 0)) == "row 79");
  CHECK(str(b.all[1]->column_name(0)) == "R1" && str(b.all[2]->command()) == "CALL 80" && b.db->messages().empty());
  // A server that leaves the results open at their end: each is asked for no more than that, and closed.
  for (Answer& r : p.results) r.stays_open = true;
  b.server.answers["CALL open()"] = p;
  (void)b.logged();
  CHECK(b.run_all("CALL open()") == DbStatus::Ok && b.all.count() == 3 && b.all[0]->row_count() == 0 && b.all[1]->row_count() == 40 && b.all[2]->row_count() == 80 && str(b.all[2]->text(79, 0)) == "row 79");
  {
    const std::string log = b.logged();
    size_t closed = 0;
    for (size_t at = log.find("CLOSE"); at != std::string::npos; at = log.find("CLOSE", at + 1)) ++closed;
    if (closed != 3) printf("   %s\n", log.c_str());
    CHECK(closed == 3 && b.db->is_open() && b.run("CALL open()") == DbStatus::Ok);
  }
  for (Answer& r : p.results) r.stays_open = false;
  // With parameters that come back, one of them a large object behind everything else.
  Value large;
  large.bytes = hex("02") + be(5, 8), large.object = "large", large.external = true;
  p.inputs = {integer("ID"), varchar("NAME"), {"DOC", 409, 0xCF, 0x8009, 1000}};
  p.outputs = p.inputs;
  p.output = {raw(le(9, 4)), text("out"), large};
  for (const size_t results : {3, 1, 0}) {
    p.results.resize(results);
    b.server.answers["CALL q(?, ?, ?)"] = p;
    const std::vector<DbParam> params = {DbParam::from_int(1), DbParam::null(), DbParam::null()};
    CHECK(b.run("CALL q(?, ?, ?)", params) == DbStatus::Ok);
    if (results == 0) CHECK(b.rows->row_count() == 1 && b.cell(0, 0) == "9" && b.cell(0, 1) == "out" && b.cell(0, 2) == "large" && str(b.rows->column_name(2)) == "DOC" && str(b.rows->command()) == "CALL");
  }
  // One that has nothing to say.
  Answer quiet;
  b.server.answers["CALL nothing()"] = quiet;
  CHECK(b.run("CALL nothing()") == DbStatus::Ok && str(b.rows->command()) == "CALL" && b.rows->row_count() == 0);
}

static void test_errors() {
  Bench b;
  CHECK(b.connect() == DbStatus::Ok);
  // The text comes from the server, over a statement of its own, after the one that failed was rolled back.
  const char* ask = "VALUES SYSPROC.SQLERRM(CAST(? AS VARCHAR(9)), CAST(? AS VARCHAR(70)), CAST(? AS VARCHAR(1)), 'en_US', 1)";
  Answer long_text = table({varchar("1", 32672)}, {{text("SQL0803N  One or more values in the INSERT statement ... \r\nare not valid. ")}});
  long_text.inputs = {varchar("1"), varchar("2"), varchar("3")};
  b.server.answers[ask] = long_text;
  b.server.answers["INSERT twice"] = failed(-803, "23505", "1\xFFS;T");
  CHECK(b.run("INSERT twice") == DbStatus::Server && b.sqlstate() == "23505" && b.message() == "SQL0803N  One or more values in the INSERT statement ... are not valid.");
  CHECK(b.server.sent.size() == 3 && b.server.sent[0].bytes == "SQL803" && b.server.sent[1].bytes == "1|S;T" && b.server.sent[2].bytes == "|" && has(str(b.db->last_error().detail.view()), "SQLCODE=-803"));
  CHECK(b.logged() == "PREPARE INSERT twice|EXECUTE|ROLLBACK|PREPARE " + std::string(ask) + "|OPEN|COMMIT" && b.db->is_open());
  // A server that does not have it: the driver's own sentence, and it is not asked again.
  b.server.answers[ask] = failed(-440, "42884", "SQLERRM", true);
  CHECK(b.run("nothing") == DbStatus::Server && b.message() == "SQL0204N  \"NOT.SCRIPTED\" is an undefined name.");
  b.logged();
  CHECK(b.run("nothing") == DbStatus::Server && b.logged() == "PREPARE nothing|ROLLBACK");
  b.server.answers["odd"] = failed(-12345, "99999", "a\xFF" "b");
  CHECK(b.run("odd") == DbStatus::Server && has(b.message(), "SQL12345N") && has(b.message(), "99999") && has(b.message(), "a"));
  // In the middle of a query, and when it is opened.
  Answer middle = table({integer("A")}, {{raw(le(1, 4))}, {raw(le(0, 4))}});
  middle.end = {-801, "22012", ""};
  b.server.answers["SELECT 1/a"] = middle;
  b.logged();
  CHECK(b.run("SELECT 1/a") == DbStatus::Server && b.sqlstate() == "22012" && !b.rows && b.logged() == "PREPARE SELECT 1/a|OPEN|ROLLBACK");
  Answer unopened = table({integer("A")}, {});
  unopened.result = {-551, "42501", "U\xFFSELECT\xFFT"};
  b.server.answers["SELECT secret"] = unopened;
  CHECK(b.run("SELECT secret") == DbStatus::Server && b.sqlstate() == "42501" && has(b.message(), "SQL0551N"));
  // Messages of the protocol itself.
  struct Reply { const char* bytes; DbStatus status; const char* part; };
  for (const Reply& r : {Reply{"124C 0006 1149 0008  0005 114A 14  0006 000C 2113", DbStatus::Protocol, "could not read"}, Reply{"1245 0006 1149 0008 0005 113F 06", DbStatus::Protocol, "conversation"}, Reply{"1233 0006 1149 0010", DbStatus::Server, "run out"},
                         Reply{"1232 0006 1149 0020", DbStatus::Server, "internal error"}, Reply{"121C 0006 1149 0008", DbStatus::Server, "may not"}, Reply{"1254 0006 1149 0008", DbStatus::Server, "middle"}, Reply{"1777 0006 1149 0008", DbStatus::Protocol, "does not know"}}) {
    Answer a;
    a.instead = hex(r.bytes);
    b.server.answers["x"] = a;
    const DbStatus status = b.run("x");
    if (status != r.status) printf("   %s: %s %s; %s\n", r.bytes, db_status_name(status), b.message().c_str(), str(b.db->last_error().detail.view()).c_str());
    CHECK(status != DbStatus::Ok && (!*r.part || status == r.status) && has(b.message(), r.part) && has(str(b.db->last_error().detail.view()), "severity"));
  }
  // Warnings.
  Answer w = changed(3);
  w.result.code = 347, w.result.state = "01605", w.result.tokens = "S.V", w.result.warnings = "W   W      ";
  b.server.answers["DELETE all"] = w;
  CHECK(b.run("DELETE all") == DbStatus::Ok && b.rows->rows_affected() == 3 && has(str(b.db->messages()), "no WHERE") && has(str(b.db->messages()), "SQL0347W"));
  CHECK(b.run("COMMIT") == DbStatus::Ok && b.db->messages().empty());
  // Diagnostics with the text in them, though nobody asked.
  Answer told = failed(-204, "42704", "T");
  Bytes& d = told.result.diagnostics;
  d = hex("00") + hex("FF") + hex("00") + le(1, 2) + Bytes(4 + 5 + 4 + 4 + 8 + 47, '\0') + be(0, 2) + hex("FF") + hex("00") + be(9, 2) + "T is gone" + hex("FF") + Bytes(6, '\xFF') + hex("FF") + hex("FF");
  b.server.answers["told"] = told;
  CHECK(b.run("told") == DbStatus::Server && b.message() == "SQL0204N  T is gone");
}

static void test_derby_texts() {
  Bench b;
  b.server.product = "CSS10150", b.server.server_class = "Apache Derby", b.server.types_name = "QTDSQLASC", b.server.little = false, b.server.sql_level = 7, b.server.database = "sample", b.server.token.clear();
  CHECK(b.connect() == DbStatus::Ok);
  Answer m;
  for (int i = 0; i < 16; ++i) m.inputs.push_back(i < 2 || (i > 3 && i < 10) || i == 15 ? integer("N") : varchar("T"));
  m.outputs = {integer("A"), varchar("B"), integer("C")};
  m.outputs.clear();
  for (int i = 0; i < 16; ++i) m.outputs.push_back(m.inputs[size_t(i)]), m.output.push_back(i == 14 ? text("Table/View 'X' does not exist.") : null());
  b.server.answers["CALL SYSIBM.SQLCAMESSAGE(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)"] = m;
  b.server.answers["q"] = failed(-1, "42X05", "X\x14" "42X05", true);
  CHECK(b.run("q") == DbStatus::Server && b.sqlstate() == "42X05" && b.message() == "Table/View 'X' does not exist." && b.server.sent.size() == 16 && b.server.sent[0].bytes == hex("FFFFFFFFFFFFFFFF"));
}

static void test_transactions() {
  Bench b;
  CHECK(b.connect() == DbStatus::Ok);
  b.server.answers["INSERT"] = changed(1);
  b.server.answers["bad"] = failed(-803, "23505", "");
  CHECK(b.db->begin() == DbStatus::Ok && b.db->in_transaction() && b.db->begin() == DbStatus::InvalidArgument && b.logged().empty());
  CHECK(b.run("INSERT") == DbStatus::Ok && b.logged() == "PREPARE INSERT|EXECUTE");
  CHECK(b.run("bad") == DbStatus::Server && b.db->in_transaction() && !has(b.logged(), "ROLLBACK"));
  CHECK(b.db->commit() == DbStatus::Ok && !b.db->in_transaction() && b.logged() == "COMMIT");
  CHECK(b.db->begin() == DbStatus::Ok && b.db->rollback() == DbStatus::Ok && !b.db->in_transaction() && b.logged() == "ROLLBACK");
  CHECK(b.db->begin() == DbStatus::Ok && b.run("commit work") == DbStatus::Ok && !b.db->in_transaction() && str(b.rows->command()) == "COMMIT" && b.logged() == "COMMIT");
  CHECK(b.db->begin() == DbStatus::Ok && b.run("--c\nRollback;") == DbStatus::Ok && !b.db->in_transaction() && b.logged() == "ROLLBACK");
  b.server.answers["ROLLBACK TO SAVEPOINT s"] = changed(0);
  CHECK(b.db->begin() == DbStatus::Ok && b.run("ROLLBACK TO SAVEPOINT s") == DbStatus::Ok && b.db->in_transaction() && b.logged() == "PREPARE ROLLBACK TO SAVEPOINT s|EXECUTE");
  // A deadlock ends it.
  Answer dead = failed(-911, "40001", "2");
  dead.rolled_back = true;
  b.server.answers["UPDATE"] = dead;
  CHECK(b.run("UPDATE") == DbStatus::Server && !b.db->in_transaction() && b.sqlstate() == "40001" && b.db->is_open());
  // The COMMIT after a statement can fail as well.
  b.server.commit = {-803, "23505", ""};
  CHECK(b.run("INSERT") == DbStatus::Server && b.sqlstate() == "23505" && !b.rows);
  CHECK(b.db->begin() == DbStatus::Ok && b.db->commit() == DbStatus::Server && b.db->in_transaction() && b.db->rollback() == DbStatus::Ok);
}

static void test_limits() {
  Bench b;
  ConnectionOptions o = options(b.a);
  o.max_result_bytes = 100000;
  CHECK(b.connect(o) == DbStatus::Ok);
  Answer big = table({varchar("A", 1000)}, {});
  for (int i = 0; i < 1000; ++i) big.rows.push_back({text(Bytes(500, 'x'))});
  b.server.answers["SELECT big"] = big;
  b.server.answers["SELECT 1"] = table({integer("1")}, {{raw(le(1, 4))}});
  CHECK(b.run("SELECT big") == DbStatus::TooLarge && !b.rows && b.db->is_open() && has(b.logged(), "CLOSE|ROLLBACK") && b.server.sessions.front().open.empty());
  CHECK(b.run("SELECT 1") == DbStatus::Ok && b.cell(0, 0) == "1");
  // One object that is too large by itself, with and without saying so before.
  for (const bool to_the_end : {false, true})
    for (const size_t size : {200000, 3000000}) {
      Value v;
      v.bytes = hex("02") + be(size, 8), v.object = Bytes(size, 'y'), v.external = true;
      b.server.by_the_end = to_the_end;
      b.server.answers["SELECT object"] = table({{"C", 409, 0xCF, 0x8009, 1 << 30}}, {{v}});
      CHECK(b.run("SELECT object") == DbStatus::TooLarge && b.db->is_open() && b.run("SELECT 1") == DbStatus::Ok);
    }
  // Many small ones together.
  std::string script;
  for (int i = 0; i < 500; ++i) script += "SELECT 1;";
  CHECK(b.run_all(script.c_str()) == DbStatus::TooLarge && b.all.count() > 100 && b.db->is_open());
  b.server.references_of = Bytes(200000, 'r');
  b.server.reference_piece = 50000;
  b.server.answers["SELECT r"] = table({{"C", 409, 0xCF, 0x8009, 1 << 30}}, {{raw(hex("03") + be(1, 8))}});
  CHECK(b.run("SELECT r") == DbStatus::TooLarge && b.db->is_open());
}

static void test_cancelling() {
  for (const bool later : {false, true}) {
    Bench b;
    CHECK(b.connect() == DbStatus::Ok);
    Answer slow = table({integer("A")}, {{raw(le(1, 4))}, {raw(le(2, 4))}});
    slow.block = 7;
    (later ? slow.waits_later : slow.waits) = true;
    b.server.answers["SELECT slow"] = slow;
    b.server.answers["SELECT 1"] = table({integer("1")}, {{raw(le(1, 4))}});
    int waits = 0;
    b.server.on_wait = [&] { if (++waits == 3) b.db->request_cancel(); };
    const DbStatus stopped = b.run("SELECT slow");
    if (b.message() != "the statement was cancelled" || b.sqlstate() != "57014") printf("   %s %s\n", b.message().c_str(), b.sqlstate().c_str());
    CHECK(stopped == DbStatus::Cancelled && b.message() == "the statement was cancelled" && b.sqlstate() == "57014" && b.db->is_open() && b.transport.opened.size() == 2);
    CHECK(has(b.logged(), "INTERRUPT") && b.run("SELECT 1") == DbStatus::Ok && b.cell(0, 0) == "1" && !b.db->in_transaction());
  }
  {   // too long
    Bench b;
    ConnectionOptions o = options(b.a);
    o.query_timeout_ms = 1000;
    o.tls = TlsMode::Require;
    CHECK(b.connect(o) == DbStatus::Ok);
    Answer slow = changed(1);
    slow.waits = true;
    b.server.answers["UPDATE slow"] = slow;
    CHECK(b.run("UPDATE slow") == DbStatus::Timeout && has(b.message(), "longer than the time limit") && b.db->is_open() && b.transport.tls_starts == 2 && b.run("COMMIT") == DbStatus::Ok);
    // In a transaction, that one goes on.
    CHECK(b.db->begin() == DbStatus::Ok && b.run("UPDATE slow") == DbStatus::Timeout && b.db->in_transaction() && b.db->rollback() == DbStatus::Ok);
  }
  for (int how = 0; how < 3; ++how) {   // a server that has no token, does not listen, or cannot be reached a second time
    Bench b;
    if (how == 0) b.server.token.clear();
    if (how == 1) b.server.interrupts = false;
    if (how == 2) b.transport.refuse_from = 1;
    CHECK(b.connect() == DbStatus::Ok);
    Answer slow = changed(1);
    slow.waits = true;
    b.server.answers["UPDATE slow"] = slow;
    b.server.on_wait = [&] { if (b.db) b.db->request_cancel(); };
    CHECK(b.run("UPDATE slow") == DbStatus::Cancelled && has(b.message(), "connection closed") && !b.db->is_open() && b.run("COMMIT") == DbStatus::Closed);
  }
  {   // between two blocks
    Bench b;
    CHECK(b.connect() == DbStatus::Ok);
    Answer rows = table({integer("A")}, {});
    for (int i = 0; i < 100; ++i) rows.rows.push_back({raw(le(i, 4))});
    rows.block = 20;
    b.server.answers["SELECT rows"] = rows;
    int fetches = 0;
    b.server.on_fetch = [&] { if (++fetches == 2) b.db->request_cancel(); };
    CHECK(b.run("SELECT rows") == DbStatus::Cancelled && b.db->is_open() && has(b.logged(), "FETCH|FETCH|CLOSE|ROLLBACK") && b.transport.opened.size() == 1);
    b.server.on_fetch = nullptr;
    CHECK(b.run("SELECT rows") == DbStatus::Ok && b.rows->row_count() == 100);
  }
}

// Db2 for z/OS and for i without the packages of the clients.
static void test_binding() {
  for (const bool allowed : {true, false}) {
    Bench b;
    b.server.product = "DSN12015", b.server.types_name = "QTDSQL370", b.server.little = false, b.server.hex_float = true;
    CHECK(b.connect() == DbStatus::Ok);
    Answer q = table({integer("A")}, {{raw(be(5, 4))}});
    q.prepare = {-805, "51002", "SAMPLE.NULLID.SYSSH200.5359534C564C3031\xFF" "DSN\xFF" "02"};
    b.server.answers["q"] = q;
    b.server.refuses_binding = !allowed;
    if (allowed) {
      CHECK(b.run("q") == DbStatus::Ok && b.cell(0, 0) == "5" && b.server.bound == 32 && b.logged() == "PREPARE q|BIND|COMMIT|PREPARE q|OPEN|COMMIT");
    } else {
      CHECK(b.run("q") == DbStatus::Server && has(b.message(), "may not make it") && b.logged() == "PREPARE q|BIND|ROLLBACK");
      CHECK(b.run("q") == DbStatus::Server && has(b.message(), "SQL0805N") && b.logged() == "PREPARE q|ROLLBACK");
    }
  }
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

static std::string listed(const DbObjectList& list) {
  std::string s;
  for (const DbObject& o : list) s += str(o.name.view()) + "[" + str(o.detail.view()) + "]" + (o.system ? "*" : "") + (o.primary_key ? "!" : "") + (o.nullable ? "" : "#") + (o.comment.empty() ? "" : "(" + str(o.comment.view()) + ")") + "\n";
  return s;
}

static void test_catalog() {
  Bench b;
  CHECK(b.connect() == DbStatus::Ok);
  // The answers, by a piece of the question that no other has.
  std::vector<std::pair<std::string, Answer>> known;
  const auto add = [&](const char* piece, Answer a) { known.push_back({piece, a}); };
  b.server.otherwise = [&](FakeDb2&, const Bytes& sql) {
    Answer found;
    int n = 0;
    for (const auto& [piece, answer] : known)
      if (has(sql, piece.c_str())) found = answer, ++n;
    if (n != 1) printf("   %d answers for %s\n", n, sql.c_str());
    CHECK(n == 1);
    for (size_t i = 0; i < sql.size(); ++i)
      if (sql[i] == '?') found.inputs.push_back(varchar("P", 128));
    return found;
  };
  const std::vector<const char*> four = {"1", "2", "3", "4"};
  add("SELECT CURRENT SCHEMA", texts({"1"}, {{"DB2INST1  "}}));
  add("FROM SYSCAT.SCHEMATA S ORDER", texts(four, {{"DB2INST1", "", nullptr, "0"}, {"SYSCAT", "", nullptr, "1"}}));
  add("T.TYPE IN ('A', 'G'", texts(four, {{"EMP", "", "people", "0"}, {"E2", "alias of X.EMP", nullptr, "0"}}));
  add("T.TYPE IN ('V', 'W')", texts(four, {{"V1", "", nullptr, "0"}}));
  add("AND T.TYPE = 'S'", texts(four, {{"M1", "refresh deferred", nullptr, "0"}}));
  add("Q.SEQTYPE IN", texts(four, {{"SEQ", "INTEGER", nullptr, "0"}}));
  const char *n = nullptr, *si = "SYSIBM";
  add("R.ROUTINETYPE = 'F'", texts({"1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "12", "13", "14"},
                                   {{"SQL1", "ADD", "S", "SQL", "Q", "adds", "A", si, "INTEGER", "4", "0", "0", n, n}, {"SQL1", "ADD", "S", "SQL", "Q", "adds", "B", si, "DECIMAL", "9", "2", "0", n, n},
                                    {"SQL2", "ADD", "S", "SQL", "Q", n, "A", si, "VARCHAR", "40", "0", "1208", "OCTETS", "40"}, {"JAVA1", "FILES", "T", "JAVA", "E", n, n, n, n, n, n, n, n, n}}));
  add("R.ROUTINETYPE = 'P'", texts({"1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "12", "13", "14"}, {{"SQL3", "PAY", "", "SQL", "Q", n, "WHO", "APP", "MONEY", "0", "0", "0", n, n}}));
  add("SELECT R.TEXT FROM SYSCAT.ROUTINES", texts({"TEXT"}, {{"CREATE FUNCTION ADD ..."}}));
  add("FROM SYSCAT.DATATYPES T WHERE T.TYPESCHEMA = ? AND T.TYPEMODULENAME", texts({"1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11"},
                                                                                      {{"MONEY", "T", n, "U", si, "DECIMAL", "9", "2", "0", n, n}, {"NUMBERS", "A", n, "U", si, "INTEGER", "4", "0", "0", n, n}, {"LINE", "F", n, "U", n, n, "0", "0", "0", n, n}}));
  const char* columns = "C.KEYSEQ, C.REMARKS";
  add(columns, texts({"1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11"},
                     {{"ID", si, "INTEGER", "4", "0", "0", n, n, "N", "1", n}, {"NAME", si, "VARCHAR", "40", "0", "1208", "CODEUNITS32", "10", "Y", n, "who"}, {"RAW", si, "CHARACTER", "8", "0", "0", n, n, "Y", n, n},
                      {"AT", si, "TIMESTAMP", "10", "6", "0", n, n, "Y", n, n}, {"AT3", si, "TIMESTAMP", "8", "3", "0", n, n, "Y", n, n}, {"F", si, "DECFLOAT", "8", "0", "0", n, n, "Y", n, n}, {"PAY", "APP", "MONEY", "0", "0", "0", n, n, "Y", n, n}}));
  add("K.TYPE IN ('P', 'U') AND (P.", texts({"1", "2", "3", "4", "5", "6"}, {{"PK", "P", "Y", "Y", "N", "ID"}, {"SQL240101123456780", "U", "Y", "Y", "N", "A"}, {"SQL240101123456780", "U", "Y", "Y", "N", "B"}}));
  add("FROM SYSCAT.CHECKS", texts({"1", "2", "3", "4"}, {{"CK", "PAY > 0", "N", "Y"}}));
  add("FROM SYSCAT.REFERENCES", texts({"1", "2", "3", "4", "5", "6", "7", "8", "9"}, {{"FK", "X", "DEPT", "C", "R", "Y", "Y", "DEPT", "ID"}, {"FK", "X", "DEPT", "C", "R", "Y", "Y", "D2", "I2"}}));
  add("FROM SYSCAT.INDEXES", texts({"1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "12", "13", "14"},
                                   {{"IX", "DB2INST1", "U", "REG", "Y", "Y", "-1", "N", "fast", "NAME", "D", n, "DB2INST1", "EMP"}, {"IX", "DB2INST1", "U", "REG", "Y", "Y", "-1", "N", "fast", "AT", "I", n, "DB2INST1", "EMP"}}));
  add("G.TRIGNAME, CASE", texts(four, {{"TR", "AFTER INSERT, UPDATE FOR EACH ROW", nullptr, "0"}}));
  add("SELECT G.TEXT", texts({"TEXT"}, {{"CREATE TRIGGER TR ..."}}));
  add("SELECT V.TEXT", texts({"TEXT"}, {{"CREATE VIEW V1 AS SELECT 1 FROM T"}}));
  add("T.BASE_TABNAME, T.TABLEORG", texts({"1", "2", "3", "4", "5", "6", "7", "8"}, {{"T", n, n, "R", "R", "N", " ", "it's people"}}));
  add("C.ROWCHANGETIMESTAMP", texts(std::vector<const char*>(26, "X"),
                              {{"ID", si, "INTEGER", "4", "0", "0", n, n, "N", n, "", "Y", "A", n, "N", "N", "N", "N", n, "1", "1", "1", "2147483647", "N", "20", "N"},
                               {"NAME", si, "VARCHAR", "40", "0", "1208", "CODEUNITS32", "10", "Y", "'x'", "I", "N", " ", n, "N", "N", "N", "N", "who", n, n, n, n, n, n, n},
                               {"UP", si, "VARCHAR", "40", "0", "1208", "OCTETS", "40", "Y", n, " ", "N", "A", "AS (UPPER(NAME))", "N", "N", "N", "N", n, n, n, n, n, n, n, n},
                               {"T0", si, "TIMESTAMP", "13", "12", "0", n, n, "N", n, " ", "N", "A", n, "N", "Y", "N", "N", n, n, n, n, n, n, n, n},
                               {"T1", si, "TIMESTAMP", "13", "12", "0", n, n, "N", n, " ", "N", "A", n, "N", "N", "Y", "N", n, n, n, n, n, n, n, n}}));
  add("SELECT P.PERIODNAME", texts({"1", "2", "3", "4", "5"}, {{"SYSTEM_TIME", "T0", "T1", "DB2INST1", "EMP_H"}}));
  add("FROM SYSCAT.SEQUENCES Q LEFT", texts(std::vector<const char*>(14, "X"), {{"S", n, n, "10", n, n, n, "1", "5", "1", "2147483647", "Y", "0", "N"}}));
  add("T.ARRAY_LENGTH", texts(std::vector<const char*>(20, "X"), {{"T", "S", si, "DECIMAL", "9", "2", "0", n, n, n, n, n, n, "0", "1208", n, n, n, "Y", n}}));
  add("K.CONSTNAME = ? AND K.TYPE IN", texts({"1", "2"}, {{"EMP", "P"}}));
  add("S.OWNER, S.REMARKS", texts({"1", "2", "3"}, {{"DB2INST1", "DB2INST1", n}}));

  const DbCatalogShape shape = b.db->catalog_shape();
  CHECK(shape.schemas && !shape.databases && !shape.cross_database && shape.objects.size() == 7 && shape.table_parts.size() == 5);
  String database(b.a), schema(b.a);
  CHECK(b.db->current_scope(&database, &schema) == DbStatus::Ok && database.equals("SAMPLE") && schema.equals("DB2INST1"));
  const auto list = [&](DbObjectKind kind, const char* object = "", const char* in = "") {
    DbObjectList out(b.a);
    const DbStatus status = b.db->list_objects(kind, DbScope{"", in, object}, &out);
    return status == DbStatus::Ok ? listed(out) : std::string("failed: ") + b.message();
  };
  const auto define = [&](DbObjectKind kind, const char* object) {
    String out(b.a);
    const DbStatus status = b.db->object_definition(kind, DbScope{"", "DB2INST1", object}, &out);
    return status == DbStatus::Ok ? str(out.view()) : std::string("failed: ") + b.message();
  };
#define SAME(actual, expected) do { const std::string is_ = actual; if (is_ != (expected)) { printf("FAILED line %d: it is\n%s\n", __LINE__, is_.c_str()); ++g_failed; } } while (0)
  SAME(list(DbObjectKind::Schema), "DB2INST1[]\nSYSCAT[]*\n");
  SAME(list(DbObjectKind::Table), "EMP[](people)\nE2[alias of X.EMP]\n");
  CHECK(b.server.sent.size() == 1 && b.server.sent[0].bytes == "DB2INST1");
  SAME(list(DbObjectKind::View, "", "S"), "V1[]\n");
  SAME(list(DbObjectKind::MaterializedView), "M1[refresh deferred]\n");
  SAME(list(DbObjectKind::Sequence), "SEQ[INTEGER]\n");
  SAME(list(DbObjectKind::Function), "ADD(INTEGER, DECIMAL(9,2))[scalar](adds)\nADD(VARCHAR(40))[scalar]\nFILES()[table, JAVA]\n");
  SAME(list(DbObjectKind::Procedure), "PAY(APP.MONEY)[]\n");
  SAME(list(DbObjectKind::Type), "MONEY[DECIMAL(9,2)]\nNUMBERS[array of INTEGER]\nLINE[row]\n");
  SAME(list(DbObjectKind::Column, "EMP"), "ID[INTEGER]!#\nNAME[VARCHAR(10 CODEUNITS32)](who)\nRAW[CHAR(8) FOR BIT DATA]\nAT[TIMESTAMP]\nAT3[TIMESTAMP(3)]\nF[DECFLOAT(16)]\nPAY[APP.MONEY]\n");
  SAME(list(DbObjectKind::Key, "EMP"), "PK[PRIMARY KEY (ID)]\nSQL240101123456780[UNIQUE (A, B)]\nCK[CHECK (PAY > 0) NOT ENFORCED]\n");
  SAME(list(DbObjectKind::ForeignKey, "EMP"), "FK[(DEPT, D2) REFERENCES X.DEPT (ID, I2) ON DELETE CASCADE ON UPDATE RESTRICT]\n");
  SAME(list(DbObjectKind::Index, "EMP"), "IX[unique (NAME DESC) include (AT)](fast)\n");
  SAME(list(DbObjectKind::Trigger, "EMP"), "TR[AFTER INSERT, UPDATE FOR EACH ROW]\n");
  SAME(list(DbObjectKind::Column), "failed: of which table?");
  SAME(list(DbObjectKind::Event), "failed: Db2 has no such objects");
  SAME(define(DbObjectKind::View, "V1"), "CREATE VIEW V1 AS SELECT 1 FROM T");
  SAME(define(DbObjectKind::Trigger, "TR"), "CREATE TRIGGER TR ...");
  SAME(define(DbObjectKind::Function, "ADD(INTEGER, DECIMAL(9,2))"), "CREATE FUNCTION ADD ...");
  CHECK(b.server.sent.size() == 2 && b.server.sent[1].bytes == "SQL1");
  SAME(define(DbObjectKind::Function, "ADD"), "failed: there are several of that name: which one is told by the types of its arguments");
  SAME(define(DbObjectKind::Function, "FILES"), "failed: the server has no text of this routine: it is not written in SQL");
  SAME(define(DbObjectKind::Function, "NONE"), "failed: there is no such object, or you may not see it");
  SAME(define(DbObjectKind::Sequence, "SEQ"), "CREATE SEQUENCE \"DB2INST1\".\"SEQ\" AS INTEGER START WITH 1 INCREMENT BY 5 MINVALUE 1 MAXVALUE 2147483647 CYCLE NO CACHE NO ORDER;\n");
  SAME(define(DbObjectKind::Type, "MONEY"), "CREATE TYPE \"DB2INST1\".\"MONEY\" AS DECIMAL(9,2) WITH STRONG TYPE RULES;\n");
  SAME(define(DbObjectKind::Key, "PK"), "ALTER TABLE \"DB2INST1\".\"EMP\" ADD CONSTRAINT \"PK\" PRIMARY KEY (\"ID\");\n");
  SAME(define(DbObjectKind::Index, "IX"), "CREATE UNIQUE INDEX \"DB2INST1\".\"IX\" ON \"DB2INST1\".\"EMP\" (\"NAME\" DESC) INCLUDE (\"AT\");\nCOMMENT ON INDEX \"DB2INST1\".\"IX\" IS 'fast';\n");
  SAME(define(DbObjectKind::Schema, "DB2INST1"), "CREATE SCHEMA \"DB2INST1\" AUTHORIZATION \"DB2INST1\";\n");
  SAME(define(DbObjectKind::Table, ""), "failed: of which object?");
  SAME(define(DbObjectKind::Table, "EMP"),
       "CREATE TABLE \"DB2INST1\".\"EMP\" (\n"
       "    \"ID\" INTEGER NOT NULL GENERATED ALWAYS AS IDENTITY (START WITH 1 INCREMENT BY 1 MINVALUE 1 MAXVALUE 2147483647 NO CYCLE CACHE 20 NO ORDER),\n"
       "    \"NAME\" VARCHAR(10 CODEUNITS32) DEFAULT 'x' IMPLICITLY HIDDEN,\n"
       "    \"UP\" VARCHAR(40) GENERATED ALWAYS AS (UPPER(NAME)),\n"
       "    \"T0\" TIMESTAMP(12) NOT NULL GENERATED ALWAYS AS ROW BEGIN,\n"
       "    \"T1\" TIMESTAMP(12) NOT NULL GENERATED ALWAYS AS ROW END,\n"
       "    PERIOD SYSTEM_TIME (\"T0\", \"T1\"),\n"
       "    CONSTRAINT \"PK\" PRIMARY KEY (\"ID\"),\n"
       "    UNIQUE (\"A\", \"B\"),\n"
       "    CONSTRAINT \"CK\" CHECK (PAY > 0) NOT ENFORCED,\n"
       "    CONSTRAINT \"FK\" FOREIGN KEY (\"DEPT\", \"D2\") REFERENCES \"X\".\"DEPT\" (\"ID\", \"I2\") ON DELETE CASCADE ON UPDATE RESTRICT\n"
       ") COMPRESS YES;\n"
       "CREATE UNIQUE INDEX \"DB2INST1\".\"IX\" ON \"DB2INST1\".\"EMP\" (\"NAME\" DESC) INCLUDE (\"AT\");\n"
       "COMMENT ON INDEX \"DB2INST1\".\"IX\" IS 'fast';\n"
       "ALTER TABLE \"DB2INST1\".\"EMP\" ADD VERSIONING USE HISTORY TABLE \"DB2INST1\".\"EMP_H\";\n"
       "COMMENT ON TABLE \"DB2INST1\".\"EMP\" IS 'it''s people';\n"
       "COMMENT ON COLUMN \"DB2INST1\".\"EMP\".\"NAME\" IS 'who';\n");
  String sql(b.a);
  CHECK(b.db->select_statement(DbObjectKind::Table, DbScope{"", "S", "a\"b"}, 100, &sql) && sql.equals("SELECT * FROM \"S\".\"a\"\"b\" FETCH FIRST 100 ROWS ONLY") && !b.db->select_statement(DbObjectKind::Sequence, DbScope{"", "S", "x"}, 1, &sql));
  DbObjectList out(b.a);
  CHECK(b.db->list_objects(DbObjectKind::Table, DbScope{"OTHER", "S", ""}, &out) == DbStatus::NotSupported);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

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

constexpr const char* kRecorded[] = {"q", "CALL p(?)", "bad", "SELECT r"};

// Logs in and runs the statements over what a server once said; gives how many of the five worked.
static int replay(const Bytes& bytes, size_t end) {
  TestAllocator a;
  int worked = 0;
  {
    RecordedTransport transport(a, bytes, end);
    CountingRandom random;
    Db2Driver driver(a, &random);
    UniquePointer<IConnection> db;
    if (driver.connect(options(a), transport, &db, nullptr) == DbStatus::Ok) {
      worked = 1;
      for (const char* sql : kRecorded) {
        UniquePointer<IResultSet> r;
        const DbParam params[] = {DbParam::from_int(1)};
        const DbStatus status = db->execute(sql, ArrayView<const DbParam>(params, strchr(sql, '?') ? 1 : 0), &r);
        worked += status == (strcmp(sql, "bad") ? DbStatus::Ok : DbStatus::Server);
        CHECK(status != DbStatus::OutOfMemory);
        if (!db->is_open() && status == DbStatus::Ok) CHECK(false);
        if (r)
          for (uint64_t row = 0; row < r->row_count(); ++row)
            for (uint32_t c = 0; c < r->column_count(); ++c) CHECK(db2::valid_utf8(r->text(row, c)));
      }
    }
  }
  CHECK(a.live == 0);
  return worked;
}

static void test_broken_bytes() {
  Bytes said;
  size_t after_login = 0;
  {
    Bench b;
    b.server.mechanisms = {3};   // (so that the arithmetic of the keys is only done once)
    b.server.security_level = 5;
    CHECK(b.connect() == DbStatus::Ok);
    after_login = b.server.sessions.front().out.size();
    std::vector<TypeCase> cases = type_cases(true, false);
    for (TypeCase& c : cases)
      if (c.value.object.size() > 1000) c.value.object = "shorter", c.value.bytes = hex("02") + be(7, 8);
    Answer q = all_types(cases);
    q.block = 400, q.result.code = 347, q.result.state = "01605", q.result.warnings = "W          ";
    b.server.answers["q"] = q;
    Answer p;
    p.inputs = p.outputs = {{"DOC", 409, 0xCF, 0x8009, 1000}};
    Value large;
    large.bytes = hex("02") + be(5, 8), large.object = "large", large.external = true;
    p.output = {large};
    p.results = {table({varchar("A")}, {{text("1")}, {null()}}), table({integer("B")}, {{raw(le(1, 4))}})};
    p.results[0].block = 6;
    b.server.answers["CALL p(?)"] = p;
    b.server.answers["bad"] = failed(-803, "23505", "1\xFFS.T");
    b.server.references_of = Bytes(300, 'r');
    b.server.reference_piece = 100;
    b.server.answers["SELECT r"] = table({{"C", 409, 0xCF, 0x8009, 1000}}, {{raw(hex("03") + be(1, 8))}});
    b.server.segment = 300;
    CHECK(b.run("q") == DbStatus::Ok && b.run("CALL p(?)", {DbParam::from_int(1)}) == DbStatus::Ok && b.run("bad") == DbStatus::Server && b.run("SELECT r") == DbStatus::Ok);
    said = b.server.sessions.front().out;
  }
  CHECK(replay(said, said.size()) == 5);
  for (size_t end = 0; end < said.size(); ++end) {
    const int worked = replay(said, end);
    if (worked > 4) printf("   cut at %zu of %zu: %d\n", end, said.size(), worked);
    CHECK(worked < 5);
  }
  for (size_t at = 0; at < said.size(); ++at)
    for (int bit = 0; bit < 8; ++bit) {
      Bytes changed = said;
      changed[at] = char(changed[at] ^ (1 << bit));
      (void)replay(changed, changed.size());
    }
  uint32_t seed = 12345;
  const auto random = [&] { return seed = seed * 1103515245 + 12345, seed >> 8; };
  for (int i = 0; i < 6000; ++i) {
    Bytes changed = said;
    for (int k = 0; k < 4; ++k) changed[after_login + random() % (said.size() - after_login)] = char(random());
    (void)replay(changed, changed.size());
  }
  // The keys and the rest of an encrypted login.
  {
    Bytes login;
    {
      Bench b;
      CHECK(b.connect() == DbStatus::Ok);
      login = b.server.sessions.front().out;
    }
    for (size_t at = 0; at < login.size(); ++at) {
      Bytes changed = login;
      changed[at] = char(changed[at] ^ (1 << at % 8));
      (void)replay(changed, changed.size());
      (void)replay(login, at);
    }
  }
}

static void test_no_memory() {
  bool finished = false;
  for (int allowed = 0; allowed < 3000 && !finished; ++allowed) {
    Bench b;
    b.server.mechanisms = {3};
    b.server.security_level = 5;
    Value large;
    large.bytes = hex("02") + be(5, 8), large.object = "large", large.external = true;
    Answer q = table({integer("A"), {"C", 409, 0xCF, 0x8009, 1000}}, {{raw(le(1, 4)), large}, {raw(le(2, 4)), null()}});
    q.block = 10;
    b.server.answers["SELECT q"] = q;
    b.server.answers["INSERT ?"] = changed(1);
    b.server.otherwise = [](FakeDb2&, const Bytes&) { return texts({"1", "2", "3", "4"}, {{"T", "", "", "0"}}); };
    ConnectionOptions o = options(b.a);
    b.a.fail_after = allowed;
    if (b.connect(o) == DbStatus::Ok) {
      const DbStatus first = b.run_all("SELECT q");
      const DbStatus second = first == DbStatus::Ok ? b.run("INSERT ?", {DbParam::from_text("t")}) : first;
      DbObjectList list(b.a);
      finished = second == DbStatus::Ok && b.db->list_objects(DbObjectKind::Table, DbScope{"", "S", ""}, &list) == DbStatus::Ok && list.count() == 1;
      if (first != DbStatus::Ok) CHECK(first == DbStatus::OutOfMemory || first == DbStatus::Closed);
    }
    b.a.fail_after = -1;
    b.all.clear();
    b.rows.reset();
    b.db.reset();
    if (finished) CHECK(allowed > 50);
  }
  CHECK(finished);
}

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_text();
  test_keys();
  test_numbers();
  test_answers();
  test_login();
  test_types();
  test_objects();
  test_statements();
  test_parameters();
  test_procedures();
  test_errors();
  test_derby_texts();
  test_transactions();
  test_limits();
  test_cancelling();
  test_binding();
  test_catalog();
  test_broken_bytes();
  test_no_memory();
  if (g_failed) {
    printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  printf("Db2Test passed\n");
  return 0;
}
