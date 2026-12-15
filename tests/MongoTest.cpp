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
// Host-side tests for the MongoDB driver, which talks to a pretend server written from the protocol description (FakeMongo.hpp): BSON of every type, cut at every byte and
// with flipped bits; the statements of the shell; logins with both kinds of SCRAM; commands and the tables made of the answers; cursors, cancelling, limits and the catalog.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <functional>
#include <string>
#include <vector>
#include "Database/Mongo/MongoConnection.hpp"
#include "Database/Mongo/MongoDriver.hpp"
#include "Database/Mongo/MongoTable.hpp"
#include "Stream/StreamBase.hpp"
#include "FakeMongo.hpp"

using namespace database;
using namespace database::mongo;

static int g_failed = 0;
static void check(bool ok, int line, const char* what) {
  if (ok) return;
  printf("FAILED line %d: %s\n", line, what);
  ++g_failed;
}
#define CHECK(...) check(static_cast<bool>(__VA_ARGS__), __LINE__, #__VA_ARGS__)

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  long long budget = -1;   // fails after so many allocations
  void* allocate(uint64_t size) override {
    if (budget == 0) return nullptr;
    if (budget > 0) --budget;
    ++live;
    return malloc(size);
  }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

// "Random" numbers: 0, 1, 2, ... from the start in each call.
struct TestRandom final : crypto::IRandom {
  bool fill(ByteView out) override {
    for (uint64_t i = 0; i < out.size(); ++i) out[i] = uint8_t(i);
    return true;
  }
};

#define BYTES(type, literal) type(literal, sizeof(literal) - 1)

static std::string str(StringView v) { return std::string(v.data() ? v.data() : "", v.size()); }
static StringView view(const std::string& s) { return StringView(s.data(), s.size()); }
static bool same(const std::string& got, const std::string& wanted, int line) {
  if (got == wanted) return true;
  printf("FAILED line %d: got  %s\n           wanted %s\n", line, got.c_str(), wanted.c_str());
  ++g_failed;
  return false;
}
#define SAME(got, wanted) same(got, wanted, __LINE__)

static std::string show(const IResultSet& r, bool types = false) {
  std::string s;
  for (uint32_t c = 0; c < r.column_count(); ++c) s += (c ? "," : "") + str(r.column_name(c)) + (types ? ":" + std::to_string(int(r.column_type(c))) : "");
  for (uint64_t i = 0; i < r.row_count(); ++i) {
    s += "|";
    for (uint32_t c = 0; c < r.column_count(); ++c) s += (c ? "," : "") + (r.is_null(i, c) ? std::string("NULL") : str(r.text(i, c)));
  }
  return s;
}

static const Bytes kId = BYTES(Bytes, "\x65\x43\x21\x00\x01\x02\x03\x04\x05\x06\x07\xff");
static const Bytes kDecimal15 = le(15, 8) + le(0x303E000000000000ull, 8);   // 1.5: 15 with the exponent -1

// A document with a value of every type.
static Bytes every_type() {
  return bdoc({{"double", bd(1.5)},
               {"string", bs("a\"b\n\xC3\xA9")},
               {"document", bo({{"x", bi(1)}, {"y", ba({bi(2), bs("z")})}})},
               {"array", ba({bi(1), bnull(), bo({})})},
               {"binary", bbin(BYTES(Bytes, "\x00\x01\xff"))},
               {"uuid", bbin(BYTES(Bytes, "\x00\x11\x22\x33\x44\x55\x66\x77\x88\x99\xaa\xbb\xcc\xdd\xee\xff"), 4)},
               {"undefined", {0x06, ""}},
               {"oid", boid(kId)},
               {"yes", bb(true)},
               {"date", bdate(1714979289123LL)},
               {"null", bnull()},
               {"regex", {0x0B, BYTES(Bytes, "^a/b\0im\0")}},
               {"pointer", {0x0C, bs("db.c").bytes + kId}},
               {"code", bs("f()", 0x0D)},
               {"symbol", bs("sym", 0x0E)},
               {"scope", {0x0F, le(4 + 8 + 12, 4) + bs("g()").bytes + bdoc({{"v", bi(1)}})}},
               {"int", bi(-5)},
               {"stamp", {0x11, le((uint64_t{1700000000} << 32) | 3, 8)}},
               {"long", bl(9007199254740993LL)},
               {"decimal", {0x13, kDecimal15}},
               {"min", {0xFF, ""}},
               {"max", {0x7F, ""}}});
}

static std::string json(const Bytes& d) {
  TestAllocator a;
  std::string s;
  {
    String out(a);
    CHECK(append_json(&out, BsonValue{BsonType::Document, view(d).bytes()}));
    s = str(out.view());
  }
  CHECK(a.live == 0);
  return s;
}

static void test_bson() {
  TestAllocator a;
  const Bytes all = every_type();
  CHECK(bson_is_valid(view(all).bytes(), a) && a.live == 0);
  SAME(json(all), std::string("{\"double\": 1.5, \"string\": \"a\\\"b\\n\xC3\xA9\", \"document\": {\"x\": 1, \"y\": [2, \"z\"]}, \"array\": [1, null, {}], \"binary\": {\"$binary\": {\"base64\": \"AAH/\", \"subType\": \"00\"}}, ") +
                      "\"uuid\": {\"$uuid\": \"00112233-4455-6677-8899-aabbccddeeff\"}, \"undefined\": {\"$undefined\": true}, \"oid\": {\"$oid\": \"6543210001020304050607ff\"}, \"yes\": true, "
                      "\"date\": {\"$date\": \"2024-05-06T07:08:09.123Z\"}, \"null\": null, \"regex\": {\"$regularExpression\": {\"pattern\": \"^a/b\", \"options\": \"im\"}}, "
                      "\"pointer\": {\"$dbPointer\": {\"$ref\": \"db.c\", \"$id\": {\"$oid\": \"6543210001020304050607ff\"}}}, \"code\": {\"$code\": \"f()\"}, \"symbol\": {\"$symbol\": \"sym\"}, "
                      "\"scope\": {\"$code\": \"g()\", \"$scope\": {\"v\": 1}}, \"int\": -5, \"stamp\": {\"$timestamp\": {\"t\": 1700000000, \"i\": 3}}, \"long\": 9007199254740993, "
                      "\"decimal\": {\"$numberDecimal\": \"1.5\"}, \"min\": {\"$minKey\": 1}, \"max\": {\"$maxKey\": 1}}");
  // Cut at every byte (in a block of its own size, for the address sanitizer), and with every bit flipped: refused, or shown somehow.
  for (size_t n = 0; n < all.size(); ++n) {
    const std::vector<char> part(all.begin(), all.begin() + n);
    CHECK(!bson_is_valid(StringView(part.data(), n).bytes(), a));
  }
  size_t good = 0;
  for (size_t bit = 0; bit < all.size() * 8; ++bit) {
    std::vector<char> part(all.begin(), all.end());
    part[bit / 8] = char(part[bit / 8] ^ (1 << (bit % 8)));
    const ConstByteView v = StringView(part.data(), part.size()).bytes();
    if (!bson_is_valid(v, a)) continue;
    ++good;
    String out(a);
    CHECK(append_json(&out, BsonValue{BsonType::Document, v}));
    TextResultSet table(a);
    CHECK(documents_to_table(a, v, "", 1 << 20, &table) == DbStatus::Ok && table.row_count() == 1);
  }
  CHECK(good > 100);

  // Nested up to the limit, and deeper.
  for (const int depth : {100, 179, 181, 5000}) {
    Bytes d = bdoc({});
    for (int i = 1; i < depth; ++i) d = bdoc({{"a", braw(d)}});
    CHECK(bson_is_valid(view(d).bytes(), a) == (depth < 180));
  }

  // Dates.
  const struct {
    int64_t ms;
    const char* text;
  } dates[] = {{0, "1970-01-01T00:00:00Z"}, {-1, "1969-12-31T23:59:59.999Z"}, {951782400000LL, "2000-02-29T00:00:00Z"}, {253402300799999LL, "9999-12-31T23:59:59.999Z"}, {-62135596800000LL, "0001-01-01T00:00:00Z"}};
  for (const auto& d : dates) {
    String s(a);
    int64_t back = 1;
    CHECK(append_iso_date(&s, d.ms) && parse_iso_date(d.text, &back) && back == d.ms);
    SAME(str(s.view()), d.text);
  }
  int64_t ms;
  CHECK(parse_iso_date("2024-05-06", &ms) && ms == 1714953600000LL && parse_iso_date("2024-05-06T07:08", &ms) && ms == 1714979280000LL && parse_iso_date("2024-05-06 09:08:09.5+02:00", &ms) && ms == 1714979289500LL);
  for (const char* bad : {"", "202", "2024-13-01", "2024-02-30", "2024-05-06T25:00", "2024-05-06x", "x"}) CHECK(!parse_iso_date(bad, &ms));

  // Decimal128: the examples of the specification and the limits. (Text in, text out.)
  const char* decimals[][2] = {{"0", "0"}, {"1.5", "1.5"}, {"-12.50", "-12.50"}, {"1E+3", "1E+3"}, {"0.000001", "0.000001"}, {"1E-7", "1E-7"}, {"9999999999999999999999999999999999", "9999999999999999999999999999999999"},
                               {"NaN", "NaN"}, {"-Infinity", "-Infinity"}, {"9.999999999999999999999999999999999E+6144", "9.999999999999999999999999999999999E+6144"}, {"1E-6176", "1E-6176"}};
  for (const auto& d : decimals) {
    uint64_t low, high;
    String s(a);
    CHECK(parse_decimal128(d[0], &low, &high) && append_decimal128(&s, low, high));
    SAME(str(s.view()), d[1]);
  }
  uint64_t low, high;
  CHECK(parse_decimal128("1.5", &low, &high) && le(low, 8) + le(high, 8) == kDecimal15);
  for (const char* bad : {"", "x", "1.2.3", "1E", "12345678901234567890123456789012345", "1E+7000"}) CHECK(!parse_decimal128(bad, &low, &high));

  // Base64.
  for (const char* const* p : (const char* const[][2]){{"", ""}, {"f", "Zg=="}, {"fo", "Zm8="}, {"foo", "Zm9v"}, {"foobar", "Zm9vYmFy"}}) {
    String s(a);
    ByteBuffer b(a);
    CHECK(append_base64(&s, StringView(p[0]).bytes()) && s.view().equals(p[1]) && parse_base64(p[1], &b) && str(StringView(b.view())) == p[0]);
  }
  ByteBuffer b(a);
  for (const char* bad : {"Zg=", "Z", "Zg==x", "Z*==", "====", "Zg==Zg=="}) CHECK(!parse_base64(bad, &b));
}

static void test_scram() {
  TestAllocator a;
  {
    // The example of RFC 7677.
    ScramConversation c(a);
    String m(a);
    CHECK(c.start(Mechanism::ScramSha256, "user", "pencil", "rOprNGfwEbeRWgbNEkqO", &m) && m.view().equals("n,,n=user,r=rOprNGfwEbeRWgbNEkqO"));
    m.clear();
    CHECK(c.handle_server_first("r=rOprNGfwEbeRWgbNEkqO%hvYDpWUa2RaTCAfuxFIlj)hNlF$k0,s=W22ZaJ0SNY7soEsUEjb6gQ==,i=4096", &m));
    SAME(str(m.view()), "c=biws,r=rOprNGfwEbeRWgbNEkqO%hvYDpWUa2RaTCAfuxFIlj)hNlF$k0,p=dHzbZapWIk4jUhN+Ute9ytag9zjfMHgsqmmiz7AndVQ=");
    CHECK(c.verify_server_final("v=6rriTRBi23WpRR/wtup+mMhUZUn/dB5nLTJRsjl95G4=") && !c.verify_server_final("v=7rriTRBi23WpRR/wtup+mMhUZUn/dB5nLTJRsjl95G4=") && !c.verify_server_final("e=no") && !c.verify_server_final(""));
    for (const char* bad : {"", "r=rOprNGfwEbeRWgbNEkqO", "r=other,s=W22ZaJ0SNY7soEsUEjb6gQ==,i=4096", "r=rOprNGfwEbeRWgbNEkqOx,s=W22ZaJ0SNY7soEsUEjb6gQ==,i=1", "r=rOprNGfwEbeRWgbNEkqOx,s=W22ZaJ0SNY7soEsUEjb6gQ==,i=99999999",
                            "r=rOprNGfwEbeRWgbNEkqOx,s=*,i=4096", "r=rOprNGfwEbeRWgbNEkqOx,s=W22ZaJ0SNY7soEsUEjb6gQ=="}) {
      ScramConversation d(a);
      String n(a);
      CHECK(d.start(Mechanism::ScramSha256, "user", "pencil", "rOprNGfwEbeRWgbNEkqO", &n));
      n.clear();
      CHECK(!d.handle_server_first(bad, &n));
    }
    // A name with the characters that mean something in the message.
    ScramConversation e(a);
    m.clear();
    CHECK(e.start(Mechanism::ScramSha1, "a=b,c", "x", "N", &m) && m.view().equals("n,,n=a=3Db=2Cc,r=N"));
    // The examples of RFC 4013.
    const char* prepared[][2] = {{"I\xC2\xADX", "IX"}, {"user", "user"}, {"USER", "USER"}, {"\xC2\xAA", "a"}, {"\xE2\x85\xA8", "IX"}, {"a\xC2\xA0" "b", "a b"}};
    for (const auto& p : prepared) {
      String s(a);
      CHECK(prepare_password(p[0], &s));
      SAME(str(s.view()), p[1]);
    }
    for (const char* bad : {"\x07", "\xFF", "\xC3"}) {
      String s(a);
      CHECK(!prepare_password(bad, &s));
    }
  }
  CHECK(a.live == 0);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Statements

static std::string parsed_with(const std::string& text, std::vector<DbParam> params, bool command) {
  TestAllocator a;
  TestRandom random;
  std::string all;
  {
    const std::vector<char> copy(text.begin(), text.end());
    MongoParser parser(a, StringView(copy.data(), copy.size()), ArrayView<const DbParam>(params.data(), params.size()));
    MongoStatement s(a);
    MongoClock clock;
    clock.known = true;
    clock.now = 1714979289123LL;
    clock.random = &random;
    for (;;) {
      const MongoParser::Result r = parser.next(clock, &s);
      if (r == MongoParser::Result::End) break;
      if (r != MongoParser::Result::Statement) {
        CHECK(r == MongoParser::Result::Bad && !parser.error().empty());
        return "!" + str(parser.error());
      }
      if (!all.empty()) all += "; ";
      if (command) {
        MongoCommand c(a);
        DbError e(a);
        if (build_command(s, "shop", clock, &c, &e) != DbStatus::Ok) {
          CHECK(e.status == DbStatus::InvalidArgument && !e.message.empty());
          return "!" + str(e.message.view());
        }
        if (str(c.database.view()) != "shop") all += str(c.database.view()) + " ";
        if (c.answer == Answer::Text) all += "text " + str(c.text.view());
        else if (!bson_is_valid(c.body.view(), a)) all += "BAD BSON";
        else all += btext(str(StringView(c.body.view())));
        continue;
      }
      static const char* const kKinds[] = {"calls", "show ", "use ", "current", "command"};
      if (s.kind != MongoStatement::Kind::Calls) all += kKinds[int(s.kind)] + str(s.name.view());
      if (!s.database.empty()) all += "<" + str(s.database.view()) + ">";
      all += str(s.collection.view());
      for (const MongoStatement::Call& c : s.calls) {
        const BsonValue list = s.arguments_of(c);
        CHECK(bson_is_valid(list.bytes, a));
        all += (s.kind == MongoStatement::Kind::Calls ? "." : "") + str(c.name.view()) + btext(str(StringView(list.bytes)), true);
      }
    }
  }
  CHECK(a.live == 0);
  return all;
}
static std::string parsed(const std::string& text, std::vector<DbParam> params = {}) { return parsed_with(text, params, false); }
static std::string built(const std::string& text) { return parsed_with(text, {}, true); }
// One value: what stands for `text` in db.c.f(text).
static std::string value(const std::string& text) {
  const std::string s = parsed("db.c.f(" + text + ")");
  return s.rfind("c.f[", 0) == 0 ? s.substr(4, s.size() - 5) : s;
}

static void test_parser() {
  // Where a call is made, and on what.
  SAME(parsed("db.orders.find({})"), "orders.find[{}]");
  SAME(parsed("  db . orders . find ( { } ) ; "), "orders.find[{}]");
  SAME(parsed("db.a.b.c.find()"), "a.b.c.find[]");
  SAME(parsed("db[\"odd name\"].find()"), "odd name.find[]");
  SAME(parsed("db.getCollection('x y').find().limit(5)\n  .sort({a:1})"), "x y.find[].limit[5].sort[{a:1}]");
  SAME(parsed("db.getSiblingDB('other').things.find()"), "<other>things.find[]");
  SAME(parsed("db.getSiblingDB('other').getCollection(\"t\").count()"), "<other>t.count[]");
  SAME(parsed("db.stats()"), ".stats[]");
  SAME(parsed("show dbs\nshow collections; use shop\nuse 'my db' // why\ndb"), "show dbs; show collections; use shop; use my db; current");
  SAME(parsed("{ping: 1}\n{\"count\": \"x\"}"), "command[{ping:1}]; command[{count:'x'}]");
  SAME(parsed("/* a */ db.c.f(/*b*/1/*c*/,// d\n2)// e\n;;db.c.g()"), "c.f[1,2]; c.g[]");
  SAME(parsed(""), "");
  SAME(parsed(" // nothing"), "");
  SAME(parsed("db.c.find()\ndb.d.find()"), "c.find[]; d.find[]");

  // Values.
  SAME(value("1, -1, +2, 2147483647, 2147483648, -2147483648, -2147483649, 9223372036854775807, -9223372036854775808, 0"), "1,-1,2,2147483647,2147483648L,-2147483648,-2147483649L,9223372036854775807L,-9223372036854775808L,0");
  SAME(value("1.5, 5.0, 1e3, .5, 5., -2.5E-1, 9223372036854775808, 0x1F, 0b101, 0o17"), "1.5d,5d,1000d,0.5d,5d,-0.25d,9.2233720368547758e+18d,31,5,15");
  SAME(value("NaN, Infinity, -Infinity, -0"), "nand,infd,-infd,-0d");
  SAME(value("true, false, null, undefined, MinKey, MaxKey, MinKey(), new MaxKey()"), "true,false,null,undefined,minkey,maxkey,minkey,maxkey");
  SAME(value("'a\"b', \"c'd\", `e\nf`, 'x\\n\\t\\x41\\u00e9\\u{1F600}\\ud83d\\ude00\\'\\q'"), "'a\"b','c'd','e\nf','x\n\tA\xC3\xA9\xF0\x9F\x98\x80\xF0\x9F\x98\x80'q'");
  SAME(value("{a: 1, 'b c': 2, \"d\": 3, $e: 4, 5: 6, new: 7,}"), "{a:1,b c:2,d:3,$e:4,5:6,new:7}");
  SAME(value("[1, [2, {x: [3,]}], ],"), "[1,[2,{x:[3]}]]");
  SAME(value("/^a\\/b[/]c/mi, /x/g"), "/^a\\/b[/]c/im,/x/");
  SAME(value("ObjectId('6543210001020304050607ff'), new ObjectId(\"6543210001020304050607FF\"), ObjectId()"), "oid(6543210001020304050607ff),oid(6543210001020304050607ff),oid(663881d90405060708090a0b)");
  SAME(value("ISODate('2024-05-06T07:08:09.123Z'), new Date(5), new Date(2024, 4, 6), Date(), new Date(ISODate('1970-01-01')), new Date(99, 0)"), "date(1714979289123),date(5),date(1714953600000),date(1714979289123),date(0),date(915148800000)");
  SAME(value("NumberInt(5), NumberInt('6'), NumberLong(7), NumberLong('9223372036854775807'), Int32(8), Long(9), Double(3), Double('2.5')"), "5,6,7L,9223372036854775807L,8,9L,3d,2.5d");
  SAME(value("NumberDecimal('1.5'), Decimal128(\"1.5\"), NumberDecimal(1.5)"), "dec(" + hexed(kDecimal15) + "),dec(" + hexed(kDecimal15) + "),dec(" + hexed(kDecimal15) + ")");
  SAME(value("UUID('00112233-4455-6677-8899-aabbccddeeff'), BinData(0, 'AAH/'), BinData(128, ''), HexData(5, '00ff'), BinData(2,'AA==')"), "bin4(00112233445566778899aabbccddeeff),bin0(0001ff),bin128(),bin5(00ff),bin2(0100000000)");
  SAME(value("Timestamp(5, 6), Timestamp({t: 1, i: 2}), RegExp('a', 'i'), Code('f()'), Code('f()', {a: 1}), DBRef('c', 5), Symbol('s')"), "ts(5,6),ts(1,2),/a/i,code(f()),code(f(),{a:1}),{$ref:'c',$id:5},symbol(s)");
  // What the driver (and MongoDB's tools) show is read back as it was.
  SAME(value(json(every_type())), btext(every_type()));
  SAME(value("{$date: {$numberLong: '5'}}, {$binary: 'AAH/', $type: '00'}, {$numberDouble: '-Infinity'}, {$numberInt: '3'}, {$numberLong: '4'}"), "date(5),bin0(0001ff),-infd,3,4L");
  SAME(value("{a: {$gt: 5, $lt: 6}}, {$regex: 'a', $options: 'i'}, {$set: {x: 1}}"), "{a:{$gt:5,$lt:6}},{$regex:'a',$options:'i'},{$set:{x:1}}");

  // Parameters.
  const uint8_t raw[] = {0, 0xFF};
  SAME(parsed("db.c.find({a: ?, b: [?, ?], c: '?'}).limit(?)\ndb.d.f(?, ?, ?)", {DbParam::from_text("x'y"), DbParam::from_int(5), DbParam::from_int(5000000000), DbParam::from_int(3), DbParam::null(), DbParam::from_real(1.5),
                                                                                 DbParam::from_bytes(ConstByteView(raw, 2))}),
       "c.find[{a:'x'y',b:[5,5000000000L],c:'?'}].limit[3]; d.f[null,1.5d,bin0(00ff)]");
  CHECK(parsed("db.c.f(?)")[0] == '!');

  // What is refused, and where it says the mistake is.
  const struct {
    const char* text;
    const char* where;
  } bad[] = {
      {"SELECT 1", "line 1, column 1"}, {"db.c.find({a 1})", "line 1, column 14"}, {"db.c.find({})\ndb.c.find({a: })", "line 2, column 15"}, {"db.c.find(", "expected ')'"}, {"db.c.find({", "expected '}'"}, {"db.c.find([1", "or ']'"},
      {"db.c.find({a:1]", "or '}'"}, {"db.c.find(x)", "expected a value"}, {"db.c.find({a: 'x})", "not closed"}, {"db.c.find({a: 'x\n'})", "not closed"}, {"db.c", "expected a call"}, {"db.c.find() db.d.find()", "end of the statement"},
      {"db.c.find().x", "expected a call"}, {"db.", "expected a name"}, {"db[5].find()", "in quotes"}, {"db.c.f(1 2)", "expected ','"}, {"db.c.f(,)", "expected a value"}, {"db.c.f(1+1)", "expected ','"}, {"db.c.f(0x)", "number"},
      {"db.c.f(12abc)", "number"}, {"db.c.f(/a)", "not closed"}, {"db.c.f(/a/q)", "flag"}, {"db.c.f(ObjectId('12'))", "24 hex"}, {"db.c.f(ObjectId(5))", "24 hex"}, {"db.c.f(NumberInt(3000000000))", "32 bits"},
      {"db.c.f(NumberLong('x'))", "whole number"}, {"db.c.f(NumberDecimal('x'))", "decimal"}, {"db.c.f(UUID('1'))", "UUID"}, {"db.c.f(BinData(0,'*'))", "Base64"}, {"db.c.f(ISODate('never'))", "date"}, {"db.c.f(foo(1))", "no function"},
      {"db.c.f(Date(Date(Date(Date(Date(1))))))", "nested"}, {"db.c.f({$oid: 'x'})", "$oid"}, {"db.c.f({$numberInt: '3000000000'})", "whole"}, {"db.c.f(`${x}`)", "worked out"}, {"db.c.f('\\ud800')", "half"}, {"db.c.f('\\xZ')", "hex"},
      {"{}", "command"}, {"use", "name"}, {"db.c.f({'a\\0b': 1})", "zero"}, {"db.c.f(/a\\", "not closed"}, {"db.c.f(function() {})", "value"}, {"db.getCollection().find()", "name"}, {"db.c.f(new 5)", "type"}, {"db.c.f(-)", "number"}};
  for (const auto& b : bad) {
    const std::string s = parsed(b.text);
    if (s[0] != '!' || s.find(b.where) == std::string::npos) printf("FAILED: %s gives %s, not %s\n", b.text, s.c_str(), b.where), ++g_failed;
  }

  // Depth: what the server takes goes through, deeper is refused without using up the stack.
  for (const int depth : {100, 170, 200, 100000}) {
    const std::string s = parsed("db.c.f(" + std::string(depth, '[') + std::string(depth, ']') + ")");
    CHECK((s[0] != '!') == (depth < 180));
  }
  CHECK(parsed("db.c.f(" + std::string(100000, '['))[0] == '!');

  // Every statement cut at every byte, and with every bit flipped: taken apart or refused, and never a document that is not well formed.
  const std::string long_one = "use a\ndb['x'].f({a: 'b\\u00e9', c: [1, 2.5, -3], d: /x[/]/i, e: ObjectId('6543210001020304050607ff'), f: new Date(2024, 4), g: {$binary: {base64: 'AAH/', subType: '00'}}}, UUID(), `x`).limit(5); {ping: 1} // end";
  for (size_t n = 0; n <= long_one.size(); ++n) parsed(long_one.substr(0, n));
  for (size_t bit = 0; bit < long_one.size() * 8; ++bit) {
    std::string s = long_one;
    s[bit / 8] = char(s[bit / 8] ^ (1 << (bit % 8)));
    parsed(s);
  }
  unsigned seed = 7;
  auto random = [&] { return seed = seed * 1103515245u + 12345u, (seed >> 16) & 0x7FFF; };
  static const char* const kPieces[] = {"db", ".c", ".f(", ")", "{", "}", "[", "]", ",", ":", "a", "'", "\"", "1", "-", ".", "/", "//", "/*", "*/", "\n", ";", "?", "$oid", "new ", "Date(", "ObjectId(", "\\", "`", "{}", "\xC2\xA0", "\xFF", "e5", "0x"};
  for (int round = 0; round < 20000; ++round) {
    std::string s = random() % 2 ? "db.c.f(" : "";
    for (int i = random() % 14; i >= 0; --i) s += kPieces[random() % (sizeof kPieces / sizeof *kPieces)];
    parsed(s);
  }
}

static void test_commands() {
  const struct {
    const char* text;
    const char* wanted;
  } cases[] = {
      {"db.o.find()", "{find:'o',filter:{}}"},
      {"db.o.find({a: 1}, {b: 0}).sort({c: -1}).limit(5).skip(2)", "{find:'o',filter:{a:1},projection:{b:0},sort:{c:-1},limit:5L,skip:2L}"},
      {"db.o.find().limit(5).limit(6).toArray()", "{find:'o',filter:{},limit:6L}"},
      {"db.o.find().limit(-5)", "{find:'o',filter:{},limit:5L,singleBatch:true}"},
      {"db.o.find({}, null, {sort: {a: 1}, limit: 3}).batchSize(10).maxTimeMS(100).hint('i').allowDiskUse().pretty()", "{find:'o',filter:{},sort:{a:1},limit:3L,batchSize:10L,maxTimeMS:100L,hint:'i',allowDiskUse:true}"},
      {"db.o.findOne({a: 1})", "{find:'o',filter:{a:1},limit:1L,singleBatch:true}"},
      {"db.o.find({a: 1}).sort({b: 1}).limit(5).count()", "{count:'o',query:{a:1}}"},
      {"db.o.find({a: 1}).skip(1).limit(5).count(true)", "{count:'o',query:{a:1},skip:1L,limit:5L}"},
      {"db.o.find({a: 1}).limit(5).size()", "{count:'o',query:{a:1},limit:5L}"},
      {"db.o.find({a: 1}).explain('executionStats')", "{explain:{find:'o',filter:{a:1}},verbosity:'executionStats'}"},
      {"db.o.aggregate([{$match: {a: 1}}, {$limit: 1}], {allowDiskUse: true})", "{aggregate:'o',pipeline:[{$match:{a:1}},{$limit:1}],cursor:{},allowDiskUse:true}"},
      {"db.o.aggregate({$match: {a: 1}}, {$limit: 1}).toArray()", "{aggregate:'o',pipeline:[{$match:{a:1}},{$limit:1}],cursor:{}}"},
      {"db.aggregate([{$currentOp: {}}])", "{aggregate:1,pipeline:[{$currentOp:{}}],cursor:{}}"},
      {"db.o.countDocuments({a: 1}, {skip: 1, limit: 2})", "{aggregate:'o',pipeline:[{$match:{a:1}},{$skip:1L},{$limit:2L},{$group:{_id:1,n:{$sum:1}}}],cursor:{}}"},
      {"db.o.countDocuments()", "{aggregate:'o',pipeline:[{$match:{}},{$group:{_id:1,n:{$sum:1}}}],cursor:{}}"},
      {"db.o.estimatedDocumentCount()", "{count:'o'}"},
      {"db.o.count({a: 1})", "{count:'o',query:{a:1}}"},
      {"db.o.distinct('a', {b: 1})", "{distinct:'o',key:'a',query:{b:1}}"},
      {"db.o.insertOne({a: 1})", "{insert:'o',documents:[{_id:oid(663881d90405060708090a0b),a:1}]}"},
      {"db.o.insertMany([{_id: 1}, {_id: 2}], {ordered: false})", "{insert:'o',documents:[{_id:1},{_id:2}],ordered:false}"},
      {"db.o.insert({_id: 1})", "{insert:'o',documents:[{_id:1}]}"},
      {"db.o.updateOne({a: 1}, {$set: {b: 2}}, {upsert: true, writeConcern: {w: 1}})", "{update:'o',updates:[{q:{a:1},u:{$set:{b:2}},multi:false,upsert:true}],writeConcern:{w:1}}"},
      {"db.o.updateMany({}, [{$set: {b: 2}}])", "{update:'o',updates:[{q:{},u:[{$set:{b:2}}],multi:true}]}"},
      {"db.o.replaceOne({a: 1}, {b: 2})", "{update:'o',updates:[{q:{a:1},u:{b:2},multi:false}]}"},
      {"db.o.deleteOne({a: 1})", "{delete:'o',deletes:[{q:{a:1},limit:1}]}"},
      {"db.o.deleteMany({})", "{delete:'o',deletes:[{q:{},limit:0}]}"},
      {"db.o.remove({a: 1}, true)", "{delete:'o',deletes:[{q:{a:1},limit:1}]}"},
      {"db.o.findOneAndUpdate({a: 1}, {$inc: {b: 1}}, {returnDocument: 'after', projection: {b: 1}})", "{findAndModify:'o',query:{a:1},update:{$inc:{b:1}},new:true,fields:{b:1}}"},
      {"db.o.findOneAndDelete({a: 1}, {sort: {b: 1}})", "{findAndModify:'o',query:{a:1},remove:true,sort:{b:1}}"},
      {"db.o.findOneAndReplace({a: 1}, {b: 1})", "{findAndModify:'o',query:{a:1},update:{b:1}}"},
      {"db.o.createIndex({a: 1, 'b.c': -1, t: 'text'})", "{createIndexes:'o',indexes:[{key:{a:1,b.c:-1,t:'text'},name:'a_1_b.c_-1_t_text'}]}"},
      {"db.o.createIndex({a: 1}, {unique: true, name: 'n'})", "{createIndexes:'o',indexes:[{key:{a:1},unique:true,name:'n'}]}"},
      {"db.o.createIndexes([{a: 1}, {b: 1}])", "{createIndexes:'o',indexes:[{key:{a:1},name:'a_1'},{key:{b:1},name:'b_1'}]}"},
      {"db.o.dropIndex('a_1')", "{dropIndexes:'o',index:'a_1'}"},
      {"db.o.dropIndexes()", "{dropIndexes:'o',index:'*'}"},
      {"db.o.getIndexes()", "{listIndexes:'o'}"},
      {"db.o.drop()", "{drop:'o'}"},
      {"db.o.renameCollection('p')", "admin {renameCollection:'shop.o',to:'shop.p'}"},
      {"db.getCollectionNames()", "{listCollections:1,nameOnly:true,authorizedCollections:true}"},
      {"db.createCollection('x', {capped: true, size: 5})", "{create:'x',capped:true,size:5}"},
      {"db.createView('v', 'o', [{$limit: 1}])", "{create:'v',viewOn:'o',pipeline:[{$limit:1}]}"},
      {"db.dropDatabase()", "{dropDatabase:1}"},
      {"db.runCommand({ping: 1, x: 2})", "{ping:1,x:2}"},
      {"db.runCommand('ping')", "{ping:1}"},
      {"db.adminCommand({listDatabases: 1})", "admin {listDatabases:1}"},
      {"db.getSiblingDB('b').o.find()", "b {find:'o',filter:{}}"},
      {"db.getSiblingDB('b')", "b text b"},
      {"{dbStats: 1}", "{dbStats:1}"},
      {"db", "text shop"},
      {"db.killOp(5)", "admin {killOp:1,op:5}"},
      {"show dbs; show collections; show users", "admin {listDatabases:1}; {listCollections:1,nameOnly:true,authorizedCollections:true}; {usersInfo:1}"},
      {"db.o.updateOne({a: 1}, {name: 'x'})", "!updateOne() takes operators such as {$set: {...}} (replaceOne() replaces the whole document)"},
      {"db.o.replaceOne({a: 1}, {$set: {a: 1}})", "!replaceOne() takes a whole document, without operators such as $set"},
      {"db.o.deleteMany()", "!deleteMany() takes a filter document ({} for all)"},
      {"db.o.updateMany()", "!updateMany() takes a filter document first ({} for all)"},
      {"db.o.find({}).foo()", "!foo() is not a call on the result of find() that is known here"},
      {"db.o.foo()", "!foo() is not a call on a collection that is known here"},
      {"db.foo()", "!foo() is not a call on a database that is known here"},
      {"db.o.find(5)", "!find() takes a filter and a projection, as documents"},
      {"db.o.find().limit('x')", "!limit must be a whole number"},
      {"db.o.find({}, {}, {foo: 1})", "!find() has no option foo"},
      {"db.o.find().count().limit(1)", "!limit() cannot follow here"},
      {"db.o.insertOne([{}])", "!insertOne() takes a document"},
      {"db.o.insertMany([])", "!insertMany() has no documents to insert"},
      {"db.o.insertMany([1])", "!insertMany() takes documents only"},
      {"db.o.drop().find()", "!find() cannot follow here"},
      {"db.o.dropIndex()", "!dropIndex() takes the name of an index or its fields (dropIndexes() drops all of them)"},
      {"show nothing", "!show knows dbs, collections, users and roles"},
  };
  for (const auto& c : cases)
    if (!SAME(built(c.text), c.wanted)) printf("           for    %s\n", c.text);
  // Every call with arguments of every kind: a command or a refusal.
  const char* const calls[] = {"find", "findOne", "aggregate", "countDocuments", "count", "estimatedDocumentCount", "distinct", "insertOne", "insertMany", "insert", "updateOne", "updateMany", "replaceOne", "deleteOne", "deleteMany", "remove",
                               "findOneAndUpdate", "findOneAndReplace", "findOneAndDelete", "createIndex", "createIndexes", "dropIndex", "dropIndexes", "getIndexes", "drop", "stats", "renameCollection", "runCommand", "createCollection",
                               "createView", "killOp", "getCollectionInfos"};
  const char* const values[] = {"", "1", "'x'", "null", "{}", "[]", "{a: 1}", "[{a: 1}]", "{$set: {a: 1}}", "{a: 1}, {a: 1}", "{}, {$set: {a: 1}}, {upsert: true}", "{}, {}, {}, {}", "'a', {}, {}", "[1]", "'a', 'b', {}", "{}, 1", "undefined, undefined"};
  for (const char* call : calls)
    for (const char* v : values)
      for (const char* on : {"db.", "db.c."}) built(std::string(on) + call + "(" + v + ")");

  TestAllocator a;
  const struct {
    const char* name;
    const char* wanted;
  } names[] = {{"orders", "db.orders"}, {"system.views", "db.system.views"}, {"a b", "db.getCollection(\"a b\")"}, {"stats", "db.getCollection(\"stats\")"}, {"1a", "db.getCollection(\"1a\")"}, {"a.", "db.getCollection(\"a.\")"}, {"q\"", "db.getCollection(\"q\\\"\")"}};
  for (const auto& n : names) {
    String s(a);
    CHECK(append_collection(&s, "", "shop", n.name));
    SAME(str(s.view()), n.wanted);
    SAME(parsed(str(s.view()) + ".find()"), std::string(n.name) + ".find[]");
  }
  String s(a);
  CHECK(append_collection(&s, "b", "shop", "c") && s.view().equals("db.getSiblingDB(\"b\").c"));
}

static void test_tables() {
  TestAllocator a;
  auto table = [&](const std::vector<Bytes>& documents, const char* columns = "", uint64_t limit = 1 << 20) {
    Bytes all;
    for (const Bytes& d : documents) all += d;
    TextResultSet t(a);
    const DbStatus s = documents_to_table(a, view(all).bytes(), columns, limit, &t);
    return s == DbStatus::Ok ? show(t, true) : std::string("!") + db_status_name(s);
  };
  auto type = [](DbType t) { return ":" + std::to_string(int(t)); };
  const std::string integer = type(DbType::Integer), real = type(DbType::Real), decimal = type(DbType::Decimal), text = type(DbType::Text);
  SAME(table({}), "");
  SAME(table({bdoc({{"a", bi(1)}, {"_id", bi(7)}}), bdoc({{"_id", bi(8)}, {"b", bs("x")}, {"a", bnull()}})}), "_id" + integer + ",a" + integer + ",b" + text + "|7,1,NULL|8,NULL,x");
  SAME(table({bdoc({{"a", bi(1)}, {"b", bi(1)}, {"c", bi(1)}}), bdoc({{"a", bd(2.5)}, {"b", {0x13, kDecimal15}}, {"c", bs("x")}})}), "a" + real + ",b" + decimal + ",c" + text + "|1,1,1|2.5,1.5,x");
  SAME(table({bdoc({{"name", bs("n")}, {"x", bi(1)}, {"type", bs("t")}})}, "type,name,gone"), "type" + text + ",name" + text + ",gone" + text + "|t,n,NULL");
  SAME(table({bdoc({{"a", bi(1)}, {"a", bi(2)}})}), "a" + integer + "|1");
  SAME(table({bdoc({{"a", bs(std::string(5000, 'x'))}})}, "", 1000), std::string("!") + db_status_name(DbStatus::TooLarge));
  BFields many;
  for (uint32_t i = 0; i < kMaxTableColumns + 2; ++i) many.push_back({"f" + std::to_string(i), bi(int(i))});
  const std::string wide = table({bdoc(many), bdoc({{"f0", bi(1)}})});
  CHECK(wide.find(",..." + type(DbType::Json) + "|0,1,") != std::string::npos && wide.find(",{\"f500\": 500, \"f501\": 501}|1,NULL") != std::string::npos);
  CHECK(a.live == 0);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// The connection

struct PairStream final : stream::StreamBase {
  explicit PairStream(FakeMongo* s) : server(s), position(s->out.size()) {}
  bool can_read() const override { return !closed_; }
  bool can_write() const override { return !closed_; }
  bool can_timeout() const override { return true; }
  stream::StreamStatus read(ByteView buffer, uint64_t* count) override {
    *count = 0;
    if (closed_) return stream::StreamStatus::Closed;
    const size_t end = std::min(server->out.size(), cut);
    if (position >= end) {
      if (server->dropped || end == cut) return stream::StreamStatus::Ok;
      waited += timeout;
      if (cancel && waited >= 300) cancel->request_cancel();
      return stream::StreamStatus::TimedOut;
    }
    const size_t n = std::min<size_t>({buffer.size(), end - position, piece});
    for (size_t i = 0; i < n; ++i) buffer[i] = uint8_t(uint8_t(server->out[position + i]) ^ ((position + i) == flip / 8 ? 1u << (flip % 8) : 0u));
    position += n;
    *count = n;
    if (on_drained && position == server->out.size()) on_drained();
    return stream::StreamStatus::Ok;
  }
  stream::StreamStatus write(ConstByteView data) override {
    if (closed_) return stream::StreamStatus::Closed;
    server->feed(data.data(), data.size());
    if (on_write) on_write();
    return stream::StreamStatus::Ok;
  }
  stream::StreamStatus set_read_timeout(uint32_t ms) override { return timeout = ms, stream::StreamStatus::Ok; }
  stream::StreamStatus set_write_timeout(uint32_t) override { return stream::StreamStatus::Ok; }
  FakeMongo* server;
  size_t position, piece = 1u << 30, cut = ~size_t{0}, flip = ~size_t{0};
  uint32_t timeout = 0;
  uint64_t waited = 0;
  IConnection* cancel = nullptr;
  std::function<void()> on_write, on_drained;   // after the client has sent something, and after it has read all there was
};

struct Session {
  explicit Session(FakeMongo* server, std::function<void(ConnectionOptions&)> change = {}, std::function<void(PairStream&)> bend = {}, bool with_random = true) : error(a), server(server) {
    ConnectionOptions o(a);
    o.host.assign("h");
    o.database.assign("shop");
    if (change) change(o);
    UniquePointer<PairStream> s = UniquePointer<PairStream>::make(a, server);
    stream = s.get();
    if (bend) bend(*s);
    status = MongoConnection::login(a, o, UniquePointer<stream::IStream>(util::move(s)), false, with_random ? &random : nullptr, &db, &error);
  }
  ~Session() {
    rows.reset();
    db.reset();
    { DbError none(a); error = util::move(none); }
    CHECK(a.live == 0);
    if (!server->problem.empty()) printf("FAILED: the server could not read a message: %s\n", server->problem.c_str()), ++g_failed;
  }
  std::string run(const char* text, std::vector<DbParam> params = {}) {
    if (!db) return "!not logged in: " + str(error.message.view());
    const DbStatus s = db->execute(text, ArrayView<const DbParam>(params.data(), params.size()), &rows);
    if (s == DbStatus::Ok) return show(*rows);
    CHECK(db->last_error().status == s && !db->last_error().message.empty() && !rows);
    return std::string("!") + db_status_name(s) + " [" + str(db->last_error().sqlstate.view()) + "] " + str(db->last_error().message.view()) + " (" + str(db->last_error().detail.view()) + ")";
  }
  std::string messages() const { return str(db->messages()); }
  TestAllocator a;
  TestRandom random;
  DbStatus status;
  DbError error;
  UniquePointer<IConnection> db;
  UniquePointer<IResultSet> rows;
  PairStream* stream;
  FakeMongo* server;
};

static void ann(ConnectionOptions& o) {
  o.user.assign("ann");
  o.password.assign("pencil");
}

static void test_logins() {
  {
    FakeMongo server;
    Session s(&server);
    CHECK(s.status == DbStatus::Ok && s.db && s.db->is_open() && s.db->server_version().equals("7.0.12") && !s.db->encrypted() && str(s.db->driver_name()) == "mongodb" && s.db->dialect() == SqlDialect::Mongo);
    CHECK(server.log.size() == 2 && server.log[0].rfind("{hello:1,client:{application:{name:'", 0) == 0 && FakeMongo::field(server.log[0], "$db") == "admin");
    CHECK(s.db->ping() == DbStatus::Ok && s.db->begin() == DbStatus::NotSupported && s.db->commit() == DbStatus::NotSupported && s.db->rollback() == DbStatus::NotSupported && !s.db->in_transaction());
    s.db->close();
    s.db->close();
    CHECK(!s.db->is_open() && s.run("db").find("closed") != std::string::npos);
  }
  for (const bool sha256 : {true, false})
    for (const bool longer : {false, true})
      for (const bool old : {false, true}) {   // the user is in admin, the options' database is another one
        FakeMongo server;
        server.need_user = "ann";
        server.sha256 = sha256;
        server.long_login = longer;
        server.old = old;
        Session s(&server, ann);
        CHECK(s.status == DbStatus::Ok && server.logged_in && s.db && s.db->ping() == DbStatus::Ok);
        int starts = 0;
        for (const std::string& l : server.log) starts += l.rfind("{saslStart", 0) == 0;
        CHECK(starts == 2);
      }
  {   // in the options' database
    FakeMongo server;
    server.need_user = "ann";
    server.user_db = "shop";
    Session s(&server, ann);
    CHECK(s.status == DbStatus::Ok && server.logged_in);
    for (const std::string& l : server.log) CHECK(l.find("pencil") == std::string::npos);
  }
  {
    FakeMongo server;
    server.need_user = "ann";
    Session s(&server, [](ConnectionOptions& o) { ann(o); o.password.assign("pen"); });
    CHECK(s.status == DbStatus::AuthFailed && !s.db && s.error.message.view().equals("Authentication failed.") && s.error.detail.view().contains(StringView("shop and admin")));
  }
  {
    FakeMongo server;
    server.need_user = "ann";
    Session s(&server);   // no user given: the login goes well, and the first command does not
    CHECK(s.status == DbStatus::Ok && s.run("db.o.find()").find("requires authentication") != std::string::npos);
  }
  {
    FakeMongo server;
    server.need_user = "ann";
    Session s(&server, ann, {}, false);
    CHECK(s.status == DbStatus::NotSupported && s.error.message.view().contains(StringView("random")));
  }
  {
    FakeMongo server;
    server.wire = 5;
    Session s(&server);
    CHECK(s.status == DbStatus::NotSupported);
  }
  {
    FakeMongo server;
    Session s(&server, [](ConnectionOptions& o) { o.database.assign("a/b"); });
    CHECK(s.status == DbStatus::InvalidArgument && server.log.empty());
  }
  {   // a member that is not the primary is asked with a read preference
    FakeMongo server;
    server.secondary = true;
    Session s(&server);
    s.run("db.o.find()");
    CHECK(FakeMongo::field(server.last(), "$readPreference") == "{mode:'primaryPreferred'}");
  }
}

static void fill(FakeMongo* server) {
  server->collections["shop.o"] = {bdoc({{"_id", bi(1)}, {"customer", bs("Ann")}, {"total", bd(12.5)}}), bdoc({{"_id", bi(2)}, {"customer", bs("Bob")}, {"tags", ba({bs("x")})}})};
  std::vector<Bytes> many;
  for (int i = 0; i < 250; ++i) many.push_back(bdoc({{"_id", bi(i)}}));
  server->collections["shop.many"] = many;
  server->collections["shop.every"] = {every_type()};
}

static void test_statements() {
  FakeMongo server;
  fill(&server);
  Session s(&server);
  SAME(s.run("db.o.find({})"), "_id,customer,total,tags|1,Ann,12.5,NULL|2,Bob,NULL,[\"x\"]");
  SAME(server.last(), "{find:'o',filter:{},$db:'shop'}");
  CHECK(s.rows->command().equals("find") && s.messages().empty());
  SAME(s.run("db.o.find({customer: ?}).limit(?)", {DbParam::from_text("x"), DbParam::from_int(1)}), "_id,customer,total|1,Ann,12.5");
  SAME(server.last(), "{find:'o',filter:{customer:'x'},limit:1L,$db:'shop'}");
  SAME(s.run("db.nothing.find()"), "");
  s.run("db.every.find()");
  CHECK(s.rows->row_count() == 1 && s.rows->column_count() == 22 && s.rows->text(0, 4).equals("\\x0001ff") && s.rows->text(0, 9).equals("2024-05-06T07:08:09.123Z") && s.rows->text(0, 7).equals("6543210001020304050607ff") && s.rows->is_null(0, 10));
  // A cursor with several batches, and a server that sends checksums, in small pieces.
  server.checksum = true;
  s.stream->piece = 7;
  s.run("db.many.find()");
  CHECK(s.rows && s.rows->row_count() == 250 && s.rows->text(249, 0).equals("249") && server.cursors.empty() && server.last().rfind("{getMore:", 0) == 0 && FakeMongo::field(server.last(), "collection") == "many");
  server.checksum = false;
  s.stream->piece = 1u << 30;
  // Commands that were typed: their cursor is followed, else the answer itself is shown.
  s.run("{find: 'many'}");
  CHECK(s.rows && s.rows->row_count() == 250);
  server.canned["dbStats"] = bdoc({{"db", bs("shop")}, {"objects", bi(5)}, {"ok", bd(1)}, {"$clusterTime", bo({})}, {"operationTime", bi(1)}});
  SAME(s.run("db.stats()"), "db,objects|shop,5");
  SAME(s.run("{ping: 1}"), "ok|1");
  SAME(s.run("db.version()"), "version|7.0.12");
  SAME(s.run("db.getName()"), "database|shop");

  server.canned["count"] = FakeMongo::ok({{"n", bi(42)}});
  SAME(s.run("db.o.find().count()"), "count|42");
  SAME(s.run("db.none.countDocuments({})"), "count|0");
  server.collections["shop.counted"] = {bdoc({{"_id", bi(1)}, {"n", bi(17)}})};
  SAME(s.run("db.counted.countDocuments({})"), "count|17");
  server.canned["distinct"] = FakeMongo::ok({{"values", ba({bs("a"), bi(2)})}});
  SAME(s.run("db.o.distinct('x')"), "value|a|2");
  server.canned["distinct"] = FakeMongo::ok({{"values", ba({bo({{"a", bi(1)}}), bi(2)})}});
  SAME(s.run("db.o.distinct('x')"), "value|{\"a\": 1}|2");
  server.canned["distinct"] = FakeMongo::ok({{"values", ba({})}});
  SAME(s.run("db.o.distinct('x')"), "value");

  // Writing.
  server.canned["insert"] = FakeMongo::ok({{"n", bi(1)}});
  SAME(s.run("db.o.insertOne({a: new Date()})"), "");
  SAME(server.last(), "{insert:'o',documents:[{_id:oid(663881d90405060708090a0b),a:date(1714979289123)}],$db:'shop'}");
  SAME(s.messages(), "inserted _id: {\"$oid\": \"663881d90405060708090a0b\"}\n");
  CHECK(s.rows->command().equals("insertOne 1") && s.rows->rows_affected() == 1);
  server.canned["update"] = FakeMongo::ok({{"n", bi(3)}, {"nModified", bi(2)}});
  s.run("db.o.updateMany({}, {$set: {a: 1}})");
  SAME(s.messages(), "found 3, changed 2\n");
  CHECK(s.rows->rows_affected() == 2);
  server.canned["update"] = FakeMongo::ok({{"n", bi(1)}, {"nModified", bi(0)}, {"upserted", ba({bo({{"index", bi(0)}, {"_id", bi(9)}})})}});
  s.run("db.o.updateOne({a: 5}, {$set: {a: 1}}, {upsert: true})");
  SAME(s.messages(), "found 0, changed 0\ninserted _id: 9\n");
  CHECK(s.rows->rows_affected() == 1);
  server.canned["delete"] = FakeMongo::ok({{"n", bi(4)}});
  s.run("db.o.deleteMany({})");
  CHECK(s.rows->rows_affected() == 4 && s.rows->command().equals("deleteMany 4"));
  server.canned["findAndModify"] = FakeMongo::ok({{"value", bo({{"_id", bi(1)}, {"a", bi(2)}})}});
  SAME(s.run("db.o.findOneAndDelete({})"), "_id,a|1,2");
  server.canned["findAndModify"] = FakeMongo::ok({{"value", bnull()}});
  SAME(s.run("db.o.findOneAndDelete({})"), "");
  server.canned["createIndexes"] = FakeMongo::ok({{"note", bs("all indexes already exist")}});
  s.run("db.o.createIndex({a: 1})");
  SAME(s.messages(), "index: a_1\nall indexes already exist\n");

  // Errors.
  server.canned["insert"] = FakeMongo::ok({{"n", bi(1)}, {"writeErrors", ba({bo({{"index", bi(1)}, {"code", bi(11000)}, {"errmsg", bs("E11000 duplicate key")}}), bo({{"index", bi(2)}, {"code", bi(11000)}, {"errmsg", bs("x")}})})}});
  SAME(s.run("db.o.insertMany([{_id: 1}, {_id: 1}, {_id: 1}])"), "!server error [11000] E11000 duplicate key (code 11000; 1 more of the documents failed; 1 document was written)");
  server.canned["insert"] = FakeMongo::ok({{"n", bi(1)}, {"writeConcernError", bo({{"code", bi(64)}, {"codeName", bs("WriteConcernFailed")}, {"errmsg", bs("waiting for replication timed out")}})}});
  CHECK(s.run("db.o.insertOne({_id: 1})").find("waiting for replication") != std::string::npos);
  SAME(s.run("db.runCommand({nonsense: 1})"), "!server error [] no such command: 'nonsense' (code 59, CommandNotFound)");
  CHECK(s.db->is_open());

  // Several statements: nothing is run if one of them is wrong.
  const size_t before = server.log.size();
  CHECK(s.run("db.o.deleteMany({})\ndb.o.find({").rfind("!invalid argument", 0) == 0 && s.run("db.o.drop()\ndb.o.foo()")[0] == '!' && s.run("db.o.find({a: ?})")[0] == '!' && s.run("db.o.find()", {DbParam::from_int(1)})[0] == '!' && s.run("use a/b")[0] == '!');
  CHECK(server.log.size() == before);
  DbResultList results(s.a);
  CHECK(s.db->execute_all("db.o.find()\nuse other\ndb; db.o.find()", &results) == DbStatus::Ok && results.count() == 4);
  SAME(show(*results[2]), "database|other");
  SAME(server.last(), "{find:'o',filter:{},$db:'other'}");
  SAME(s.messages(), "using the database other\n");
  CHECK(s.db->execute_all("use shop\ndb.nope()", &results) == DbStatus::InvalidArgument && results.count() == 0);
  CHECK(s.db->execute_all("db.o.find()\n{nonsense: 1}\ndb.o.find()", &results) == DbStatus::Server && results.count() == 1);
  SAME(s.run("// nothing"), "");
}

static void test_trouble() {
  {   // cancelling while the server works closes the connection
    FakeMongo server;
    Session s(&server);
    server.silent = true;
    s.stream->cancel = s.db.get();
    CHECK(s.db->can_cancel() && s.run("db.o.find()")[0] == '!' && s.db->last_error().status == DbStatus::Cancelled && !s.db->is_open() && s.stream->waited < 1000);
  }
  {   // between two parts of the answer: the cursor is given back, and the connection stays
    FakeMongo server;
    fill(&server);
    Session s(&server);
    server.batch = 10;
    int parts = 0;
    s.stream->on_write = [&] { ++parts; };
    s.db->request_cancel();   // (one from before does not count)
    s.run("db.many.find()");
    CHECK(parts == 25 && s.rows && s.rows->row_count() == 250);
    parts = 0;
    s.stream->on_drained = [&] {
      if (parts == 3) s.db->request_cancel();
    };
    CHECK(s.run("db.many.find()")[0] == '!' && s.db->last_error().status == DbStatus::Cancelled && s.db->is_open() && parts == 4 && server.cursors.empty());
    s.stream->on_drained = {};
    SAME(s.run("{ping: 1}"), "ok|1");
  }
  {
    FakeMongo server;
    Session s(&server, [](ConnectionOptions& o) { o.query_timeout_ms = 2000; });
    server.silent = true;
    CHECK(s.run("db.o.find()")[0] == '!' && s.db->last_error().status == DbStatus::Timeout && !s.db->is_open() && s.stream->waited == 2000);
    CHECK(s.run("db.o.find()")[0] == '!' && s.db->last_error().status == DbStatus::Closed);
  }
  {
    FakeMongo server;
    Session s(&server);
    server.drop = true;
    CHECK(s.run("db.o.find()")[0] == '!' && s.db->last_error().status == DbStatus::ConnectionLost && !s.db->is_open());
  }
  {
    FakeMongo server;
    Session s(&server);
    server.bad_response = 1;
    CHECK(s.run("db.o.find()")[0] == '!' && s.db->last_error().status == DbStatus::Protocol && !s.db->is_open());
  }
  {
    FakeMongo server;
    Session s(&server);
    server.canned["find"] = FakeMongo::ok({{"cursor", bo({{"id", bl(5)}, {"firstBatch", ba({bi(1)})}, {"ns", bs("a.b")}})}});
    CHECK(s.run("db.o.find()")[0] == '!' && s.db->last_error().status == DbStatus::Protocol);
  }
  {   // over the limit, in several parts: the cursor is given back
    FakeMongo server;
    fill(&server);
    server.batch = 20;
    Session s(&server, [](ConnectionOptions& o) { o.max_result_bytes = 1000; });
    CHECK(s.run("db.many.find()")[0] == '!' && s.db->last_error().status == DbStatus::TooLarge && s.db->is_open() && server.cursors.empty() && server.last().rfind("{killCursors:'many'", 0) == 0);
    SAME(s.run("{ping: 1}"), "ok|1");
    // ... and in one that is larger than anything may be.
    server.collections["shop.big"] = {bdoc({{"a", bs(std::string(3 << 20, 'x'))}})};
    CHECK(s.run("db.big.find()")[0] == '!' && s.db->last_error().status == DbStatus::TooLarge && s.db->is_open());
    SAME(s.run("{ping: 1}"), "ok|1");
  }
  // The server's bytes cut at every place and with every bit flipped: an error or some answer, and nothing left behind.
  auto conversation = [](std::function<void(PairStream&)> bend) {
    FakeMongo server;
    server.collections["shop.o"] = {bdoc({{"_id", bi(1)}, {"a", bs("x")}, {"b", bo({{"c", bd(1)}})}}), bdoc({{"_id", boid(kId)}})};
    server.batch = 1;
    server.collections["shop.$cmd.listCollections"] = {bdoc({{"name", bs("o")}, {"type", bs("collection")}, {"options", bo({})}})};
    server.collections["shop.$cmd.listIndexes.o"] = {bdoc({{"v", bi(2)}, {"key", bo({{"_id", bi(1)}})}, {"name", bs("_id_")}}), bdoc({{"v", bi(2)}, {"key", bo({{"a", bi(-1)}})}, {"name", bs("a_-1")}, {"unique", bb(true)}})};
    server.canned["update"] = FakeMongo::ok({{"n", bi(1)}, {"nModified", bi(0)}, {"upserted", ba({bo({{"index", bi(0)}, {"_id", bi(9)}})})}});
    {
      Session s(&server, [](ConnectionOptions& o) { o.query_timeout_ms = o.connect_timeout_ms = 200; o.max_result_bytes = 1 << 16; }, bend);
      if (s.status != DbStatus::Ok) return server.out.size();
      s.run("db.o.find()");
      s.run("db.o.updateOne({}, {$set: {a: new Date()}})");
      DbObjectList list(s.a);
      String text(s.a);
      DbScope scope;
      scope.object = "o";
      (void)s.db->object_definition(DbObjectKind::Collection, scope, &text);
      (void)s.db->list_objects(DbObjectKind::Column, scope, &list);
      (void)s.db->list_objects(DbObjectKind::Index, scope, &list);
    }
    return server.out.size();
  };
  const size_t size = conversation({});
  CHECK(size > 1000);
  for (size_t cut = 0; cut < size; ++cut) conversation([&](PairStream& p) { p.cut = cut; });
  for (size_t bit = 0; bit < size * 8; ++bit) conversation([&](PairStream& p) { p.flip = bit; });
  // Memory runs out at every place, also during a login.
  for (long long budget = 0; budget < 1200; budget += budget < 400 ? 1 : 3) {
    FakeMongo server;
    fill(&server);
    server.need_user = "ann";
    server.batch = 100;
    TestAllocator a;
    TestRandom random;
    {
      ConnectionOptions o(a);
      ann(o);
      DbError e(a);
      UniquePointer<IConnection> db;
      UniquePointer<PairStream> stream = UniquePointer<PairStream>::make(a, &server);
      a.budget = budget;
      if (MongoConnection::login(a, o, UniquePointer<stream::IStream>(util::move(stream)), false, &random, &db, &e) == DbStatus::Ok) {
        UniquePointer<IResultSet> rows;
        (void)db->execute("use shop\ndb.every.find({a: [1, {b: ObjectId()}]})\ndb.many.find()", &rows);
        DbObjectList list(a);
        DbScope scope;
        scope.object = "every";
        (void)db->list_objects(DbObjectKind::Column, scope, &list);
        (void)db->list_objects(DbObjectKind::Collection, scope, &list);
      }
    }
    CHECK(a.live == 0 && server.problem.empty());
  }
}

static std::string names(const DbObjectList& list) {
  std::string s;
  for (const DbObject& o : list) s += str(o.name.view()) + ":" + str(o.detail.view()) + (o.system ? " (system)" : "") + (o.primary_key ? " (key)" : "") + (o.kind == DbObjectKind::Column && o.nullable ? " (null)" : "") + "; ";
  return s;
}

static void test_catalog() {
  FakeMongo server;
  fill(&server);
  server.canned["listDatabases"] = FakeMongo::ok({{"databases", ba({bo({{"name", bs("admin")}, {"sizeOnDisk", bl(40960)}}), bo({{"name", bs("shop")}, {"sizeOnDisk", bd(5242880)}})})}});
  server.collections["shop.$cmd.listCollections"] = {
      bdoc({{"name", bs("view")}, {"type", bs("view")}, {"options", bo({{"viewOn", bs("o")}, {"pipeline", ba({bo({{"$limit", bi(1)}})})}})}}),
      bdoc({{"name", bs("o")}, {"type", bs("collection")}, {"options", bo({})}}),
      bdoc({{"name", bs("system.views")}, {"type", bs("collection")}, {"options", bo({})}}),
      bdoc({{"name", bs("log")}, {"type", bs("collection")}, {"options", bo({{"capped", bb(true)}, {"size", bi(4096)}})}}),
      bdoc({{"name", bs("heat")}, {"type", bs("timeseries")}, {"options", bo({{"timeseries", bo({{"timeField", bs("t")}})}})}})};
  server.collections["shop.$cmd.listIndexes.o"] = {
      bdoc({{"v", bi(2)}, {"key", bo({{"_id", bi(1)}})}, {"name", bs("_id_")}}),
      bdoc({{"v", bi(2)}, {"key", bo({{"customer", bi(1)}, {"total", bd(-1)}})}, {"name", bs("by_customer")}, {"unique", bb(true)}, {"expireAfterSeconds", bi(60)}}),
      bdoc({{"v", bi(2)}, {"key", bo({{"_fts", bs("text")}, {"_ftsx", bi(1)}})}, {"name", bs("words")}, {"weights", bo({{"note", bi(1)}})}})};
  Session s(&server);
  const DbCatalogShape shape = s.db->catalog_shape();
  CHECK(shape.databases && !shape.schemas && shape.cross_database && shape.objects.size() == 2 && shape.table_parts.size() == 2);
  DbObjectList list(s.a);
  DbScope scope;
  CHECK(s.db->list_objects(DbObjectKind::Database, scope, &list) == DbStatus::Ok);
  SAME(names(list), "admin:40 KB (system); shop:5120 KB; ");
  for (const size_t batch : {101, 2}) {
    server.batch = batch;
    CHECK(s.db->list_objects(DbObjectKind::Collection, scope, &list) == DbStatus::Ok);
    SAME(names(list), "heat:time series; log:capped; o:; system.views: (system); ");
  }
  CHECK(s.db->list_objects(DbObjectKind::View, scope, &list) == DbStatus::Ok);
  SAME(names(list), "view:on o; ");
  scope.object = "o";
  CHECK(s.db->list_objects(DbObjectKind::Index, scope, &list) == DbStatus::Ok);
  SAME(names(list), "_id_:_id; by_customer:customer, total descending; unique, expires after 60 s; words:_fts text, _ftsx; ");
  CHECK(s.db->list_objects(DbObjectKind::Column, scope, &list) == DbStatus::Ok);
  SAME(names(list), "_id:int (key); customer:string; total:double (null); tags:array (null); ");
  SAME(server.log[server.log.size() - 1].substr(0, 8), "{find:'o");
  String text(s.a);
  CHECK(s.db->object_definition(DbObjectKind::Collection, scope, &text) == DbStatus::Ok);
  SAME(str(text.view()), "db.createCollection(\"o\");\ndb.o.createIndex({\"customer\": 1, \"total\": -1.0}, {\"name\": \"by_customer\", \"unique\": true, \"expireAfterSeconds\": 60});\n"
                         "db.o.createIndex({\"note\": \"text\"}, {\"name\": \"words\", \"weights\": {\"note\": 1}});\n");
  CHECK(built(str(text.view()))[0] == '{');   // (it can be run)
  scope.object = "view";
  CHECK(s.db->object_definition(DbObjectKind::View, scope, &text) == DbStatus::Ok);
  SAME(str(text.view()), "db.createView(\"view\", \"o\", [{\"$limit\": 1}]);\n");
  CHECK(s.db->list_objects(DbObjectKind::Index, scope, &list) == DbStatus::Ok && list.count() == 0);
  scope.object = "log";
  CHECK(s.db->object_definition(DbObjectKind::Collection, scope, &text) == DbStatus::Ok);
  SAME(str(text.view()), "db.createCollection(\"log\", {\"capped\": true, \"size\": 4096});\n");
  scope.object = "gone";
  CHECK(s.db->object_definition(DbObjectKind::Collection, scope, &text) == DbStatus::Server && s.db->list_objects(DbObjectKind::Index, scope, &list) == DbStatus::Server && s.db->list_objects(DbObjectKind::Table, scope, &list) == DbStatus::NotSupported);

  scope.object = "o";
  CHECK(s.db->select_statement(DbObjectKind::Collection, scope, 100, &text) && text.view().equals("db.o.find({}).limit(100)"));
  scope.object = "a-b";
  scope.database = "other";
  CHECK(s.db->select_statement(DbObjectKind::View, scope, 5, &text) && text.view().equals("db.getSiblingDB(\"other\").getCollection(\"a-b\").find({}).limit(5)") && !s.db->select_statement(DbObjectKind::Index, scope, 5, &text));
  CHECK(s.db->list_objects(DbObjectKind::Collection, scope, &list) == DbStatus::Ok && list.count() == 0 && FakeMongo::field(server.last(), "$db") == "other");
  String database(s.a), schema(s.a);
  CHECK(s.db->use_database("other") == DbStatus::Ok && s.db->current_scope(&database, &schema) == DbStatus::Ok && database.view().equals("other") && schema.empty());
  CHECK(s.db->use_database("") == DbStatus::InvalidArgument && s.db->use_database("a b") == DbStatus::InvalidArgument && s.db->use_database("shop") == DbStatus::Ok);

  server.unauthorized = true;
  CHECK(s.db->list_objects(DbObjectKind::Database, DbScope(), &list) == DbStatus::Ok);
  server.canned.clear();
  CHECK(s.db->list_objects(DbObjectKind::Database, DbScope(), &list) == DbStatus::Ok);
  SAME(names(list), "shop:; ");
  CHECK(s.db->list_objects(DbObjectKind::Collection, DbScope(), &list) == DbStatus::Ok && list.count() == 4 && s.db->last_error().status == DbStatus::Ok);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// The driver: TLS from the first byte or not at all

struct FakeTransport final : IDatabaseTransport {
  explicit FakeTransport(allocators::IAllocator& a) : allocator(a) {}
  DbStatus open(const Endpoint& e, const TlsProbe* p, UniquePointer<stream::IStream>* out, bool* encrypted, DbError*) override {
    probe = p != nullptr;
    port = e.port;
    *encrypted = false;
    *out = UniquePointer<stream::IStream>(UniquePointer<PairStream>::make(allocator, &server));
    return DbStatus::Ok;
  }
  DbStatus start_tls(const Endpoint& e, TlsFraming framing, UniquePointer<stream::IStream>*, DbError* error) override {
    CHECK(server.log.empty() && framing == TlsFraming::None);   // (nothing was said in the clear)
    ++handshakes;
    tls = e.tls;
    if (tls_works) return DbStatus::Ok;
    error->set(DbStatus::TlsFailed, "no");
    return DbStatus::TlsFailed;
  }
  allocators::IAllocator& allocator;
  FakeMongo server;
  bool probe = false, tls_works = true;
  int handshakes = 0;
  uint16_t port = 0;
  TlsMode tls = TlsMode::Disable;
};

static void test_driver() {
  TestAllocator a;
  {
    TestRandom random;
    MongoDriver driver(a, &random);
    CHECK(str(driver.name()) == "mongodb" && str(driver.display_name()) == "MongoDB" && driver.default_port() == 27017 && !driver.login_fields().user_required);
    CHECK(driver.handles_scheme("mongodb") && driver.handles_scheme("mongo") && !driver.handles_scheme("redis"));
    const struct {
      const char* url;
      int handshakes;
      TlsMode tls;
    } cases[] = {{"mongodb://h", 0, TlsMode::Disable}, {"mongodb://h/shop?sslmode=prefer", 0, TlsMode::Disable}, {"mongodb://h?sslmode=require", 1, TlsMode::Require}, {"mongo://h:7000?sslmode=no-verify", 1, TlsMode::RequireUnverified}};
    for (const auto& c : cases) {
      FakeTransport t(a);
      ConnectionOptions o(a);
      UniquePointer<IConnection> db;
      DbError e(a);
      CHECK(parse_database_url(c.url, &o, &e) && driver.connect(o, t, &db, &e) == DbStatus::Ok && db->encrypted() == (c.handshakes != 0));
      CHECK(!t.probe && t.handshakes == c.handshakes && t.tls == c.tls && t.port == (o.port ? 7000 : 27017));
    }
    FakeTransport t(a);
    t.tls_works = false;
    ConnectionOptions o(a);
    UniquePointer<IConnection> db;
    CHECK(driver.connect(o, t, &db, nullptr) == DbStatus::InvalidArgument);
    CHECK(parse_database_url("mongodb://h?sslmode=require", &o) && driver.connect(o, t, &db, nullptr) == DbStatus::TlsFailed && !db && t.server.log.empty());
  }
  CHECK(a.live == 0);
}

int main() {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  test_bson();
  test_scram();
  test_parser();
  test_commands();
  test_tables();
  test_logins();
  test_statements();
  test_trouble();
  test_catalog();
  test_driver();
  if (g_failed) printf("%d checks failed\n", g_failed);
  else printf("MongoTest: all tests passed\n");
  return g_failed ? 1 : 0;
}
