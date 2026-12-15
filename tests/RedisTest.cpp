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
// Host-side tests for the Redis and Valkey driver, which talks to a pretend server written from the protocol description (FakeRedis.hpp): the protocol parser
// with every type of RESP2 and RESP3, cut at every byte and with flipped bits; command lines with redis-cli's quoting; logins; the tables made of the answers;
// transactions, cancelling, limits and the catalog.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <functional>
#include <string>
#include <vector>
#include "Database/Redis/RedisConnection.hpp"
#include "Database/Redis/RedisDriver.hpp"
#include "Database/Redis/RedisShape.hpp"
#include "Stream/StreamBase.hpp"
#include "FakeRedis.hpp"

using namespace database;
using namespace database::redis;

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

// A literal with zero bytes in it.
#define BYTES(type, literal) type(literal, sizeof(literal) - 1)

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
static bool same(const std::string& got, const std::string& wanted, int line) {
  if (got == wanted) return true;
  printf("FAILED line %d: got  %s\n           wanted %s\n", line, got.c_str(), wanted.c_str());
  ++g_failed;
  return false;
}
#define SAME(got, wanted) same(got, wanted, __LINE__)

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Command lines

static std::string parsed(const char* text, std::vector<DbParam> params = {}) {
  TestAllocator a;
  std::string s;
  {
    CommandScript script(a);
    DbError e(a);
    const DbStatus status = parse_commands(text, ArrayView<const DbParam>(params.data(), params.size()), &script, &e);
    if (status != DbStatus::Ok) return std::string("!") + db_status_name(status) + ": " + str(e.message.view());
    uint64_t at = 0;
    for (const uint32_t n : script.counts) {
      for (uint32_t i = 0; i < n; ++i) s += "<" + str(script.words[at++].view()) + ">";
      s += ";";
    }
  }
  CHECK(a.live == 0);
  return s;
}

static void test_command_lines() {
  SAME(parsed("SET a 1"), "<SET><a><1>;");
  SAME(parsed("  GET\ta  \r\n\n# a comment\n  # another\nDEL b c"), "<GET><a>;<DEL><b><c>;");
  SAME(parsed("SET k \"a b\\n\\x41\\x00\\\"\\q\\\\\""), BYTES(std::string, "<SET><k><a b\nA\0\"q\\>;"));
  SAME(parsed("SET k 'it\\'s \\n \"x\"'"), "<SET><k><it's \\n \"x\">;");
  SAME(parsed("SET k \"\" ''"), "<SET><k><><>;");
  SAME(parsed("SET k ab\"c d\""), "<SET><k><abc d>;");   // (redis-cli: a quote may start inside a word)
  SAME(parsed("SET \"\\xZZ\""), "<SET><xZZ>;");
  SAME(parsed("ECHO #no"), "<ECHO><#no>;");
  SAME(parsed(""), "");
  for (const char* bad : {"SET \"a", "SET 'a", "SET \"a\"b", "SET 'a'b", "SET \"a\\", "SET \"a\\\"", "SET \""}) CHECK(parsed(bad).rfind("!", 0) == 0);
  CHECK(parsed("PING\nSET \"a").find("(line 2)") != std::string::npos);

  // Parameters.
  const uint8_t raw[] = {0, 0xFF, '\n'};
  SAME(parsed("SET ? ?", {DbParam::from_text("a b\""), DbParam::from_int(-5)}), "<SET><a b\"><-5>;");
  SAME(parsed("X ? ? ? '?' ?? a?", {DbParam::from_bool(true), DbParam::from_real(1.5), DbParam::from_bytes(ConstByteView(raw, 3))}), BYTES(std::string, "<X><1><1.5><\0\xFF\n><?><?><a?>;"));
  SAME(parsed("KEYS ?"), "<KEYS><?>;");
  SAME(parsed("KEYS ??"), "<KEYS><?" "?>;");
  CHECK(parsed("SET a ?", {DbParam::null()}).rfind("!invalid argument", 0) == 0);
  CHECK(parsed("SET ? ?", {DbParam::from_int(1)}).rfind("!", 0) == 0 && parsed("SET ?", {DbParam::from_int(1), DbParam::from_int(2)}).rfind("!", 0) == 0);

  // Whatever the text is, it is taken apart or refused; what append_word() writes reads back as it was.
  unsigned seed = 1;
  auto random = [&] { return seed = seed * 1103515245u + 12345u, (seed >> 16) & 0x7FFF; };
  TestAllocator a;
  for (int round = 0; round < 3000; ++round) {
    std::string s;
    static const char kPieces[] = "\"'\\x0a #?\n\tGz\xC3\xA9\xFF\x01";
    for (int i = random() % 12; i >= 0; --i) s += kPieces[random() % (sizeof kPieces - 1)];
    parsed(s.c_str());
    String word(a);
    CHECK(append_word(&word, view(s)));
    std::string line = "ECHO " + str(word.view());
    CHECK(line.find('\n') == std::string::npos);
    CommandScript script(a);
    DbError e(a);
    const bool ok = parse_commands(view(line), ArrayView<const DbParam>(), &script, &e) == DbStatus::Ok && script.words.count() == 2 && str(script.words[1].view()) == s;
    CHECK(ok);
  }
  String t(a);
  CHECK(append_display(&t, "caf\xC3\xA9 ok\n") && str(t.view()) == "caf\xC3\xA9 ok\n");
  t.clear();
  CHECK(append_display(&t, BYTES(StringView, "\x00\xff\"\x7f")) && str(t.view()) == "\"\\x00\\xff\\\"\\x7f\"");
  // Text that is not UTF-8: cut short, too long a form, a surrogate, beyond the last character, a control character of two bytes.
  for (const char* bad : {"\xC3", "\xC0\xAF", "\xED\xA0\x80", "\xF4\x90\x80\x80", "\xC2\x85", "\x80", "\xFF", "\xE2\x82"}) CHECK(!is_readable_text(bad));
  CHECK(is_readable_text("\xE2\x82\xAC \xF0\x9F\x98\x80"));
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// The protocol

static std::string dump(const ReplyRef& r) {
  static const char* const kNames[] = {"status", "error", "int", "bulk", "null", "double", "bool", "big", "verbatim", "array", "map", "set", "push"};
  std::string s = kNames[static_cast<int>(r.type())];
  if (!r.is_container()) return r.is_null() ? s : s + "(" + str(r.text()) + ")";
  s += "[";
  ReplyRef item;
  uint32_t n = 0;
  for (ReplyItems items(r); items.next(&item); ++n) s += (n ? " " : "") + dump(item);
  CHECK(n == r.count());
  return s + "]";
}

// Parses `bytes` in pieces of `piece`: the dump of the answer, or "more", "bad", "too large".
static std::string parse(const Bytes& bytes, size_t piece = 1u << 30, uint64_t limit = 1u << 20, size_t* rest = nullptr) {
  TestAllocator a;
  std::string s = "more";
  {
    ReplyParser parser(a, limit);
    parser.start();
    size_t at = 0;
    while (at < bytes.size()) {
      const std::string part = bytes.substr(at, piece);   // (a copy of its own size, for the address sanitizer)
      uint64_t used = 0;
      const ReplyParser::Result r = parser.feed(view(part).bytes(), &used);
      at += used;
      if (r == ReplyParser::Result::Bad) return CHECK(parser.problem()[0] != 0), "bad";
      if (r == ReplyParser::Result::NoMemory) return "memory";
      if (r == ReplyParser::Result::Done) {
        s = parser.too_large() ? "too large" : dump(ReplyRef(parser.reply()));
        break;
      }
      CHECK(used == part.size());
    }
    if (rest) *rest = bytes.size() - at;
  }
  CHECK(a.live == 0);
  return s;
}

static void test_protocol() {
  const struct {
    Bytes bytes;
    const char* wanted;
  } cases[] = {
      {"+OK\r\n", "status(OK)"},
      {"-ERR no\r\n", "error(ERR no)"},
      {":-42\r\n", "int(-42)"},
      {"$5\r\nhe\r\nl\r\n", "bulk(he\r\nl)"},
      {"$0\r\n\r\n", "bulk()"},
      {"$-1\r\n", "null"},
      {"*-1\r\n", "null"},
      {"*0\r\n", "array[]"},
      {"_\r\n", "null"},
      {",1.5e3\r\n", "double(1.5e3)"},
      {",-inf\r\n", "double(-inf)"},
      {",nan\r\n", "double(nan)"},
      {"#t\r\n", "bool(true)"},
      {"#f\r\n", "bool(false)"},
      {"(3492890328409238509324850943850943825024385\r\n", "big(3492890328409238509324850943850943825024385)"},
      {"!9\r\nSYNTAX no\r\n", "error(SYNTAX no)"},
      {"=8\r\ntxt:some\r\n", "verbatim(some)"},
      {"*3\r\n:1\r\n*2\r\n+a\r\n*0\r\n$1\r\nb\r\n", "array[int(1) array[status(a) array[]] bulk(b)]"},
      {"%2\r\n+a\r\n:1\r\n+b\r\n%1\r\n+c\r\n_\r\n", "map[status(a) int(1) status(b) map[status(c) null]]"},
      {"~2\r\n+a\r\n+b\r\n", "set[status(a) status(b)]"},
      {">2\r\n+message\r\n+x\r\n", "push[status(message) status(x)]"},
      {"|1\r\n+ttl\r\n:3600\r\n$1\r\nx\r\n", "bulk(x)"},
      {"*2\r\n:1\r\n|1\r\n+a\r\n*1\r\n:5\r\n:2\r\n", "array[int(1) int(2)]"},
      {"|0\r\n+x\r\n", "status(x)"},
      {"$?\r\n;4\r\nHell\r\n;5\r\no wor\r\n;2\r\nld\r\n;0\r\n", "bulk(Hello world)"},
      {"*?\r\n:1\r\n*1\r\n:2\r\n.\r\n", "array[int(1) array[int(2)]]"},
      {"%?\r\n+a\r\n:1\r\n.\r\n", "map[status(a) int(1)]"},
      {"~?\r\n.\r\n", "set[]"},
      {"*2\r\n*?\r\n$?\r\n;1\r\nx\r\n;0\r\n.\r\n:3\r\n", "array[array[bulk(x)] int(3)]"},
  };
  for (const auto& c : cases) {
    size_t rest = 0;
    SAME(parse(c.bytes + "+next\r\n", 1u << 30, 1u << 20, &rest), c.wanted);
    CHECK(rest == 7);
    SAME(parse(c.bytes, 1), c.wanted);
    SAME(parse(c.bytes, 3), c.wanted);
    for (size_t cut = 0; cut < c.bytes.size(); ++cut) CHECK(parse(c.bytes.substr(0, cut)) == "more");
    for (size_t bit = 0; bit < c.bytes.size() * 8; ++bit) {
      Bytes broken = c.bytes;
      broken[bit / 8] = char(broken[bit / 8] ^ (1 << (bit % 8)));
      parse(broken);   // (anything but a crash)
      parse(broken, 2, 60);
    }
  }
  for (const char* bad : {"hello\r\n", "\r\n", "\n", ":\r\n", ":1x\r\n", ":99999999999999999999\r\n", "$-2\r\n", "$x\r\n", "$99999999999\r\n", "*-2\r\n", "*9999999999\r\n", "%-5\r\n", ",abc\r\n", "#x\r\n",
                          "(12a\r\n", "(\r\n", "_x\r\n", "$1\r\nab\r\n", "=2\r\nab\r\n", ".\r\n", "*1\r\n.\r\n", "*?\r\n.x\r\n", "$?\r\n:1\r\n", "$?\r\n;-1\r\n", "+OK\n", "%?\r\n+a\r\n.\r\n", ">?\r\n"})
    if (parse(bad) != "bad") CHECK(!"refused"), printf("   %s\n", bad);

  // Depth: as much as is allowed, and one more.
  auto nested = [](int depth) {
    Bytes b;
    for (int i = 0; i < depth; ++i) b += "*1\r\n";
    return b + ":1\r\n";
  };
  CHECK(parse(nested(ReplyParser::kMaxDepth)).rfind("array[", 0) == 0 && parse(nested(ReplyParser::kMaxDepth + 1)) == "bad" && parse(nested(100000)) == "bad");
  // A line without an end.
  CHECK(parse("+" + Bytes(ReplyParser::kMaxLine + 10, 'x')) == "bad");
  // Over the limit the answer is read to its end all the same: the next one is found.
  size_t rest = 0;
  CHECK(parse("*2\r\n" + r_bulk(Bytes(5000, 'x')) + "*1\r\n|1\r\n+a\r\n+b\r\n:1\r\n+next\r\n", 7, 1000, &rest) == "too large");
  CHECK(parse(r_list(std::vector<Bytes>(1000, "_\r\n")) + "+next\r\n", 1u << 30, 1000, &rest) == "too large" && rest == 7);
  CHECK(parse("*?\r\n" + r_bulk(Bytes(5000, 'x')) + ".\r\n", 1u << 30, 1000) == "too large" && parse("=2000\r\ntxt:" + Bytes(1996, 'x') + "\r\n", 9, 1000) == "too large");

  TestAllocator a;
  {
    ByteBuffer out(a);
    const StringView words[] = {"SET", "", BYTES(StringView, "a\0\r")};
    CHECK(append_command(&out, words) && str(StringView(out.view())) == BYTES(std::string, "*3\r\n$3\r\nSET\r\n$0\r\n\r\n$3\r\na\0\r\r\n"));
  }
  CHECK(a.live == 0);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Tables

static std::string shaped(const std::vector<std::string>& words, const Bytes& reply, std::string* notes = nullptr, std::vector<std::string> queued = {}) {
  TestAllocator a;
  std::string s;
  {
    ReplyParser parser(a, 1u << 20);
    parser.start();
    uint64_t used;
    if (parser.feed(view(reply).bytes(), &used) != ReplyParser::Result::Done) return "not an answer";
    std::vector<StringView> w, q;
    for (const std::string& x : words) w.push_back(view(x));
    for (const std::string& x : queued) q.push_back(view(x));
    TextResultSet out(a);
    String n(a);
    CHECK(shape_reply(ArrayView<const StringView>(w.data(), w.size()), parser.reply(), ArrayView<const StringView>(q.data(), q.size()), &out, &n) && out.complete());
    s = show(out);
    if (notes) *notes = str(n.view());
  }
  CHECK(a.live == 0);
  return s;
}

static void test_tables() {
  const Bytes pair = r_list({r_bulk("a"), r_bulk("1"), r_bulk("b"), r_bulk("2")});
  SAME(shaped({"GET", "x"}, r_bulk("hi")), "value|hi");
  SAME(shaped({"GET", "x"}, "$-1\r\n"), "value|NULL");
  SAME(shaped({"GET", "x"}, r_bulk(BYTES(Bytes, "\0\xFF"))), "value|\"\\x00\\xff\"");
  SAME(shaped({"LRANGE", "l", "0", "9"}, r_bulks({"x", "y"})), "value|x|y");
  SAME(shaped({"LRANGE", "l", "0", "9"}, "*0\r\n"), "value");
  SAME(shaped({"MGET", "a", "b"}, r_list({r_bulk("1"), "$-1\r\n"})), "value|1|NULL");
  SAME(shaped({"hgetall", "h"}, pair), "field,value|a,1|b,2");
  SAME(shaped({"HGETALL", "h"}, "*0\r\n"), "field,value");
  SAME(shaped({"HGETALL", "h"}, "%1\r\n" + r_bulk("a") + r_bulk("1")), "field,value|a,1");
  SAME(shaped({"HGETALL", "h"}, r_bulks({"a", "b", "c"})), "value|a|b|c");   // (not what it should be: shown as it is)
  SAME(shaped({"EVAL", "..."}, "%1\r\n:1\r\n*2\r\n+a\r\n%1\r\n+b,\r\n_\r\n"), "field,value|1,[a, {\"b,\": (nil)}]");
  SAME(shaped({"CONFIG", "GET", "*"}, pair), "field,value|a,1|b,2");
  SAME(shaped({"HRANDFIELD", "h", "2", "WITHVALUES"}, r_list({r_bulks({"a", "1"}), r_bulks({"b", "2"})})), "field,value|a,1|b,2");
  SAME(shaped({"HRANDFIELD", "withvalues", "2"}, pair), "value|a|1|b|2");
  SAME(shaped({"ZRANGE", "z", "0", "-1", "withscores"}, pair), "member,score|a,1|b,2");
  SAME(shaped({"ZRANGE", "z", "0", "-1", "WITHSCORES"}, r_list({r_list({r_bulk("a"), ",1.5\r\n"})})), "member,score|a,1.5");
  SAME(shaped({"ZRANGE", "withscores", "0", "-1"}, pair), "value|a|1|b|2");
  SAME(shaped({"ZUNION", "2", "withscores", "b"}, pair), "value|a|1|b|2");
  SAME(shaped({"ZUNION", "1", "b", "WITHSCORES"}, pair), "member,score|a,1|b,2");
  SAME(shaped({"ZUNION", "x"}, pair), "value|a|1|b|2");
  SAME(shaped({"ZPOPMIN", "z"}, r_list({r_bulk("a"), ",1\r\n"})), "member,score|a,1");
  SAME(shaped({"BZPOPMIN", "z", "0"}, r_bulks({"z", "a", "1"})), "key,member,score|z,a,1");
  SAME(shaped({"BLPOP", "z", "1"}, "*-1\r\n"), "key,value");
  SAME(shaped({"ZMPOP", "1", "z", "MIN"}, r_list({r_bulk("z"), r_list({r_bulks({"a", "1"}), r_bulks({"b", "2"})})})), "key,member,score|z,a,1|z,b,2");
  SAME(shaped({"LMPOP", "1", "l", "LEFT"}, r_list({r_bulk("l"), r_bulks({"a", "b"})})), "key,value|l,a|l,b");

  std::string notes;
  SAME(shaped({"SCAN", "0"}, r_list({r_bulk("17"), r_bulks({"a", "b"})}), &notes), "key|a|b");
  SAME(notes, "next cursor: 17\n");
  SAME(shaped({"SSCAN", "s", "17"}, r_list({r_bulk("0"), "*0\r\n"}), &notes), "member");
  SAME(notes, "next cursor: 0 (there is no more)\n");
  SAME(shaped({"HSCAN", "h", "0"}, r_list({r_bulk("0"), pair})), "field,value|a,1|b,2");
  SAME(shaped({"HSCAN", "h", "0", "NOVALUES"}, r_list({r_bulk("0"), r_bulks({"a", "b"})})), "field|a|b");
  SAME(shaped({"ZSCAN", "z", "0"}, r_list({r_bulk("0"), pair})), "member,score|a,1|b,2");

  const Bytes first = r_list({r_bulk("1-1"), r_bulks({"t", "20", "h", "5"})}), second = r_list({r_bulk("1-2"), r_bulks({"h", "6", "w", "x"})}), gone = r_list({r_bulk("1-3"), "*-1\r\n"});
  SAME(shaped({"XRANGE", "s", "-", "+"}, r_list({first, second, gone})), "id,t,h,w|1-1,20,5,NULL|1-2,NULL,6,x|1-3,NULL,NULL,NULL");
  SAME(shaped({"XRANGE", "s", "-", "+"}, r_list({first, r_list({r_bulk("1-4"), r_bulks({"t", "1", "t", "2"})}), gone})), "id,field,value|1-1,t,20|1-1,h,5|1-4,t,1|1-4,t,2|1-3,NULL,NULL");
  SAME(shaped({"XRANGE", "s", "-", "+"}, "*0\r\n"), "id");
  SAME(shaped({"XREAD", "STREAMS", "s", "0"}, r_list({r_list({r_bulk("s"), r_list({first})}), r_list({r_bulk("u"), r_list({second})})})), "stream,id,t,h,w|s,1-1,20,5,NULL|u,1-2,NULL,6,x");
  SAME(shaped({"XREAD", "STREAMS", "s", "0"}, "%1\r\n" + r_bulk("s") + r_list({first})), "stream,id,t,h|s,1-1,20,5");
  SAME(shaped({"XREAD", "STREAMS", "s", "$"}, "*-1\r\n"), "stream,id");
  SAME(shaped({"XCLAIM", "s", "g", "c", "0", "1-1", "JUSTID"}, r_bulks({"1-1"})), "value|1-1");
  SAME(shaped({"XAUTOCLAIM", "s", "g", "c", "0", "0"}, r_list({r_bulk("0-0"), r_list({first}), r_bulks({"0-9"})}), &notes), "id,t,h|1-1,20,5");
  SAME(notes, "entries that no longer exist: [0-9]\nnext cursor: 0-0 (there is no more)\n");
  SAME(shaped({"XPENDING", "s", "g"}, r_list({r_int(3), r_bulk("1-1"), r_bulk("1-3"), r_list({r_bulks({"ann", "2"}), r_bulks({"bob", "1"})})})),
       "field,value|entries,3|first id,1-1|last id,1-3|consumer ann,2|consumer bob,1");
  SAME(shaped({"XPENDING", "s", "g"}, r_list({r_int(0), "$-1\r\n", "$-1\r\n", "*-1\r\n"})), "field,value|entries,0|first id,NULL|last id,NULL");
  SAME(shaped({"XPENDING", "s", "g", "-", "+", "9"}, r_list({r_list({r_bulk("1-1"), r_bulk("ann"), r_int(9), r_int(1)})})), "id,consumer,idle_ms,deliveries|1-1,ann,9,1");
  SAME(shaped({"XINFO", "GROUPS", "s"}, r_list({r_bulks({"name", "g", "consumers", "1"}), r_bulks({"name", "h", "lag", "0"})})), "name,consumers,lag|g,1,NULL|h,NULL,0");
  SAME(shaped({"XINFO", "STREAM", "s"}, r_list({r_bulk("length"), r_int(1), r_bulk("first-entry"), first})), "field,value|length,1|first-entry,[1-1, [t, 20, h, 5]]");
  SAME(shaped({"ACL", "LOG"}, r_list({"%1\r\n+count\r\n:1\r\n"})), "count|1");
  {   // entries with little in common
    std::vector<Bytes> entries;
    for (int i = 0; i < 80; ++i) entries.push_back(r_list({r_bulk("1-" + std::to_string(i)), r_bulks({"f" + std::to_string(i), "v"})}));
    CHECK(shaped({"XRANGE", "s", "-", "+"}, r_list(entries)).rfind("id,field,value|1-0,f0,v|1-1,f1,v|", 0) == 0);
  }

  SAME(shaped({"INFO"}, r_bulk("# Server\r\nversion:7\r\n\r\n# Memory\r\nused:5:6\r\n")), "section,field,value|Server,version,7|Memory,used,5:6");
  SAME(shaped({"INFO"}, "=14\r\ntxt:# A\r\nb:1\r\n\r\n"), "section,field,value|A,b,1");
  SAME(shaped({"CLUSTER", "INFO"}, r_bulk("cluster_state:ok\r\ncluster_size:3\r\n")), "field,value|cluster_state,ok|cluster_size,3");
  SAME(shaped({"CLIENT", "LIST"}, r_bulk("id=3 addr=1.2.3.4:5 name=\nid=4 name=x cmd=get\n")), "id,addr,name,cmd|3,1.2.3.4:5,,NULL|4,NULL,x,get");
  SAME(shaped({"CLUSTER", "NODES"}, r_bulk("abc myself\ndef slave\n")), "value|abc myself|def slave");
  SAME(shaped({"MEMORY", "DOCTOR"}, "=10\r\ntxt:a\r\nb\r\n\r\n"), "value|a|b");
  SAME(shaped({"SLOWLOG", "GET"}, r_list({r_list({r_int(1), r_int(2), r_int(3), r_bulks({"GET", "a b"}), r_bulk("1.2.3.4:5"), r_bulk("")}), r_list({r_int(0), r_int(2), r_int(3), r_bulks({"GET"})})})),
       "id,time,microseconds,command,client,client_name|1,2,3,[GET, a b],1.2.3.4:5,|0,2,3,[GET],NULL,NULL");
  SAME(shaped({"GEOPOS", "g", "a", "b"}, r_list({r_bulks({"13.3", "38.1"}), "*-1\r\n"})), "longitude,latitude|13.3,38.1|NULL,NULL");
  SAME(shaped({"TIME"}, r_bulks({"17", "5"})), "seconds,microseconds|17,5");
  SAME(shaped({"EVAL", "x"}, r_list({r_list({":1\r\n", "+a\r\n"}), r_list({":2\r\n", "+b\r\n"})})), "1,2|1,a|2,b");
  SAME(shaped({"EVAL", "x"}, r_list({":1\r\n", "-ERR no\r\n", r_bulks({"p", "q"})})), "value|1|(error) ERR no|[p, q]");
  SAME(shaped({"EXEC"}, r_list({"+OK\r\n", ":2\r\n"}), nullptr, {"SET", "INCR"}), "command,value|SET,OK|INCR,2");
  SAME(shaped({"EXEC"}, r_list({"+OK\r\n"}), nullptr, {"SET", "INCR"}), "value|OK");

  // Every command with every kind of answer: shown somehow, whatever it is.
  const Bytes answers[] = {"+OK\r\n", ":1\r\n", "_\r\n", "*0\r\n", "%0\r\n", r_bulk(""), r_bulk("a\nb=c d\n# x"), pair, r_list({pair, pair}), r_list({r_bulk("0"), pair}), r_list({r_bulk("0"), r_list({first})}), r_list({first, gone}),
                           r_list({"_\r\n", "_\r\n"}), r_list({"_\r\n", "*0\r\n"}), "%1\r\n*0\r\n*1\r\n_\r\n", r_list({"%0\r\n", "%1\r\n*1\r\n:1\r\n:2\r\n"}), r_list({r_int(1), "*0\r\n", pair, "_\r\n"}), r_list({"*0\r\n"}), "=4\r\ntxt:\r\n"};
  for (const char* command : {"GET", "HGETALL", "HRANDFIELD k 1 WITHVALUES", "ZRANGE k 0 1 WITHSCORES", "ZPOPMIN k", "BZPOPMIN k 0", "BLPOP k 0", "LMPOP 1 k LEFT", "ZMPOP 1 k MIN", "SCAN 0", "HSCAN k 0", "ZSCAN k 0",
                              "XRANGE k - +", "XREAD", "XAUTOCLAIM", "XPENDING", "INFO", "CLIENT LIST", "CLUSTER NODES", "XINFO GROUPS k", "COMMAND", "SLOWLOG GET", "GEOPOS k", "TIME", "EXEC", "LCS a b IDX"}) {
    std::vector<std::string> words(1);
    for (const char* c = command; *c; ++c) *c == ' ' ? words.push_back("") : words.back().push_back(*c);
    for (const Bytes& b : answers) shaped(words, b);
  }
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// The connection

struct PairStream final : stream::StreamBase {
  explicit PairStream(FakeRedis* s) : server(s), position(s->out.size()) {}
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
    for (size_t i = 0; i < n; ++i) buffer[i] = uint8_t(server->out[position + i]) ^ ((position + i) == flip / 8 ? uint8_t(1u << (flip % 8)) : 0);
    position += n;
    *count = n;
    return stream::StreamStatus::Ok;
  }
  stream::StreamStatus write(ConstByteView data) override {
    if (closed_) return stream::StreamStatus::Closed;
    server->feed(data.data(), data.size());
    return stream::StreamStatus::Ok;
  }
  stream::StreamStatus set_read_timeout(uint32_t ms) override { return timeout = ms, stream::StreamStatus::Ok; }
  stream::StreamStatus set_write_timeout(uint32_t) override { return stream::StreamStatus::Ok; }
  FakeRedis* server;
  size_t position, piece = 1u << 30, cut = ~size_t{0}, flip = ~size_t{0};
  uint32_t timeout = 0;
  uint64_t waited = 0;
  IConnection* cancel = nullptr;
};

struct Session {
  explicit Session(FakeRedis* server, std::function<void(ConnectionOptions&)> change = {}, std::function<void(PairStream&)> bend = {}) : error(a) {
    ConnectionOptions o(a);
    o.host.assign("h");
    if (change) change(o);
    UniquePointer<PairStream> s = UniquePointer<PairStream>::make(a, server);
    stream = s.get();
    if (bend) bend(*s);
    status = RedisConnection::login(a, o, UniquePointer<stream::IStream>(util::move(s)), false, &db, &error);
  }
  ~Session() {
    rows.reset();
    db.reset();
    { DbError none(a); error = util::move(none); }
    CHECK(a.live == 0);
  }
  std::string run(const char* text, std::vector<DbParam> params = {}) {
    if (!db) return "!not logged in: " + str(error.message.view());
    const DbStatus s = db->execute(text, ArrayView<const DbParam>(params.data(), params.size()), &rows);
    if (s == DbStatus::Ok) return show(*rows);
    CHECK(db->last_error().status == s && !db->last_error().message.empty() && !rows);
    return std::string("!") + db_status_name(s) + " [" + str(db->last_error().sqlstate.view()) + "] " + str(db->last_error().message.view());
  }
  TestAllocator a;
  DbStatus status;
  DbError error;
  UniquePointer<IConnection> db;
  UniquePointer<IResultSet> rows;
  PairStream* stream;
};

static void test_logins() {
  {
    FakeRedis server;
    Session s(&server);
    CHECK(s.status == DbStatus::Ok && s.db && s.db->is_open() && s.db->server_version().equals("7.4.1") && !s.db->encrypted() && str(s.db->driver_name()) == "redis" && s.db->dialect() == SqlDialect::Redis);
    CHECK(server.protocol == 3 && FakeRedis::join(server.log[0]) == "HELLO 3" && server.client_name == "TheoryCraftOS" && server.log.size() == 2);
    s.db->close();
    s.db->close();
    CHECK(!s.db->is_open() && s.run("PING").find("closed") != std::string::npos);
  }
  auto login = [](const char* user, const char* password, const char* database = "") {
    return [=](ConnectionOptions& o) { o.user.assign(user), o.password.assign(password), o.database.assign(database), o.application_name.assign("my app"); };
  };
  for (const bool old : {false, true}) {
    FakeRedis server;
    server.old = old;
    server.password = "s3 cret";
    {
      Session s(&server, login("", "s3 cret", "3"));
      CHECK(s.status == DbStatus::Ok && server.database == 3 && server.client_name == "my-app" && str(s.db->server_version()) == (old ? "5.0.14" : "7.4.1") && server.protocol == (old ? 2 : 3));
      String database(s.a), schema(s.a);
      CHECK(s.db->current_scope(&database, &schema) == DbStatus::Ok && database.view().equals("3") && schema.empty());
    }
    server.logged_in = false;
    Session wrong(&server, login("", "nope"));
    CHECK(wrong.status == DbStatus::AuthFailed && !wrong.db && wrong.error.status == DbStatus::AuthFailed && wrong.error.message.view().contains(StringView("password")));
    Session none(&server, login("", ""));
    CHECK(none.status == DbStatus::AuthFailed && !none.db && none.error.detail.view().contains(StringView("wants a password")));
  }
  {   // a user (ACL)
    FakeRedis server;
    server.user = "ann", server.password = "x";
    Session s(&server, login("ann", "x"));
    CHECK(s.status == DbStatus::Ok && FakeRedis::join(server.log[0]) == "HELLO 3 AUTH ann x");
    server.logged_in = false;
    Session wrong(&server, login("", "x"));
    CHECK(wrong.status == DbStatus::AuthFailed);
  }
  {
    FakeRedis server;
    Session s(&server, login("", "", "shop"));
    CHECK(s.status == DbStatus::InvalidArgument && server.log.empty());
    Session t(&server, login("", "", "99"));
    CHECK(t.status == DbStatus::Server && t.error.message.view().contains(StringView("out of range")));
  }
  {
    FakeRedis server;
    server.silent = true;
    Session s(&server);
    CHECK(s.status == DbStatus::Timeout && s.error.status == DbStatus::Timeout && s.stream == s.stream);
    FakeRedis gone;
    gone.drop = true;
    Session t(&gone);
    CHECK(t.status == DbStatus::ConnectionLost);
    FakeRedis denied;
    denied.canned["HELLO 3"] = "";
    denied.old = true;
    denied.canned["HELLO 3"] = r_error("DENIED Redis is running in protected mode");
    Session u(&denied);
    CHECK(u.status == DbStatus::Server && u.error.message.view().contains(StringView("protected mode")));
  }
}

static void test_commands() {
  for (const bool old : {false, true}) {
    FakeRedis server;
    server.old = old;
    server.pushes = old ? 0 : 2;
    Session s(&server, {}, [](PairStream& p) { p.piece = 5; });
    CHECK(s.status == DbStatus::Ok);
    if (!s.db) continue;
    SAME(s.run("GET text"), "value|hello");
    CHECK(s.rows->command().equals("GET") && s.rows->rows_affected() == 1);
    SAME(s.run("get nothing"), "value|NULL");
    SAME(s.run("GET binary"), "value|\"\\x00\\xff\\\"a\\\\\"");
    SAME(s.run("HGETALL hash"), "field,value|name,Ada|born,1815");
    SAME(s.run("ZRANGE zset 0 -1 WITHSCORES"), "member,score|ann,1|bob,2.5");
    CHECK(s.rows->column_type(1) == DbType::Real);
    SAME(s.run("SMEMBERS set"), "value|a|b");
    SAME(s.run("DEL a b c"), "value|3");
    CHECK(s.rows->rows_affected() == 3 && s.rows->command().equals("DEL") && s.rows->column_type(0) == DbType::Integer);
    SAME(s.run("ARGS ? '?' ? \"a b\"", {DbParam::from_text("x y\n"), DbParam::from_int(7)}), "value|x y\n|?|7|a b");
    SAME(s.run("INFO").substr(0, 41), "section,field,value|Server,redis_version,");
    // Errors leave the connection as it is.
    SAME(s.run("GET hash"), "!server error [] WRONGTYPE Operation against a key holding the wrong kind of value");
    SAME(s.run("NOSUCH x").substr(0, 40), "!server error [] ERR unknown command 'NO");
    server.canned["GET far"] = r_error("MOVED 3999 127.0.0.1:6381");
    SAME(s.run("GET far"), "!server error [MOVED] 3999 127.0.0.1:6381");
    CHECK(s.db->last_error().detail.view().contains(StringView("another node")));
    SAME(s.run("GET 'x"), "!invalid argument [] the quotes are not closed, or text follows a closing quote (line 1)");
    CHECK(s.db->is_open());
    // Several lines.
    SAME(s.run("SET a 1\n# then\nGET text"), "value|hello");
    DbResultList all(s.a);
    CHECK(s.db->execute_all("SET a 1\nGET text\nSMEMBERS set", &all) == DbStatus::Ok && all.count() == 3 && show(*all[0]) == "value|OK" && show(*all[2]) == "value|a|b");
    const size_t before = server.log.size();
    CHECK(s.db->execute_all("GET text\nGET hash\nGET text", &all) == DbStatus::Server && all.count() == 1 && server.log.size() == before + 2);
    CHECK(s.db->execute_all("GET text\nGET \"", &all) == DbStatus::InvalidArgument && all.count() == 0 && server.log.size() == before + 2);   // (nothing runs when a line is wrong)
    SAME(s.run("# nothing"), "");
    // What would never end.
    for (const char* c : {"SUBSCRIBE news", "psubscribe *", "MONITOR", "SYNC", "CLIENT REPLY OFF", "UNSUBSCRIBE"}) CHECK(s.run(c).rfind("!", 0) == 0 && s.db->last_error().status == DbStatus::NotSupported);
    CHECK(server.log.size() == before + 2 && s.db->ping() == DbStatus::Ok);
    SAME(s.run("SCAN 0"), "key|stream|text|hash|odd \"key\"\n");
    CHECK(s.db->messages().equals("next cursor: 17\n"));
    s.run("GET text");
    CHECK(s.db->messages().empty());
    CHECK(s.db->begin() == DbStatus::Ok && s.run("RESET") == "value|RESET" && !s.db->in_transaction());
    SAME(s.run("QUIT"), "value|OK");
    CHECK(!s.db->is_open());
  }
}

static void test_transactions() {
  FakeRedis server;
  Session s(&server);
  CHECK(!s.db->in_transaction() && s.db->begin() == DbStatus::Ok && s.db->in_transaction());
  SAME(s.run("SET a 1"), "value|QUEUED");
  SAME(s.run("SELECT 4"), "value|QUEUED");
  DbObjectList list(s.a);
  CHECK(s.db->list_objects(DbObjectKind::Entry, DbScope(), &list) == DbStatus::NotSupported && s.db->use_database("1") == DbStatus::NotSupported);
  String database(s.a), schema(s.a);
  CHECK(s.db->current_scope(&database, &schema) == DbStatus::Ok && database.view().equals("0"));
  SAME(s.run("EXEC"), "command,value|SET,OK|SELECT,OK");
  CHECK(!s.db->in_transaction() && s.db->current_scope(&database, &schema) == DbStatus::Ok && database.view().equals("4"));
  CHECK(s.db->begin() == DbStatus::Ok && s.db->begin() == DbStatus::Server && s.db->in_transaction() && s.db->rollback() == DbStatus::Ok && !s.db->in_transaction());
  CHECK(s.db->commit() == DbStatus::Server && s.db->rollback() == DbStatus::Server);
  // One of the commands fails: the others are done, and commit() says so.
  CHECK(s.db->begin() == DbStatus::Ok && s.run("SET a 1")[0] == 'v' && s.run("GET hash")[0] == 'v' && s.db->commit() == DbStatus::Server);
  CHECK(s.db->last_error().message.view().starts_with("GET: WRONGTYPE") && !s.db->in_transaction());
  CHECK(s.db->begin() == DbStatus::Ok && s.run("SET a 1")[0] == 'v' && s.db->commit() == DbStatus::Ok);
  // A watched key changed; a command was not even taken.
  server.queueing = false;
  server.canned["MULTI"] = r_status("OK");
  server.canned["EXEC"] = "*-1\r\n";
  CHECK(s.db->begin() == DbStatus::Ok && s.db->commit() == DbStatus::Server && s.db->last_error().message.view().contains(StringView("WATCH")));
  server.canned["EXEC"] = r_error("EXECABORT Transaction discarded because of previous errors.");
  CHECK(s.db->begin() == DbStatus::Ok && s.db->commit() == DbStatus::Server && !s.db->in_transaction());
}

static void test_trouble() {
  {   // cancelling closes the connection
    FakeRedis server;
    Session s(&server);
    server.silent = true;
    s.stream->cancel = s.db.get();
    CHECK(s.db->can_cancel());
    CHECK(s.run("BLPOP x 0").rfind("!", 0) == 0 && s.db->last_error().status == DbStatus::Cancelled && !s.db->is_open() && s.stream->waited < 1000);
  }
  {   // a cancel from before does not count
    FakeRedis server;
    Session s(&server);
    s.db->request_cancel();
    SAME(s.run("GET text"), "value|hello");
  }
  {
    FakeRedis server;
    Session s(&server, [](ConnectionOptions& o) { o.query_timeout_ms = 2000; });
    server.silent = true;
    CHECK(s.run("GET text").rfind("!", 0) == 0 && s.db->last_error().status == DbStatus::Timeout && !s.db->is_open() && s.stream->waited == 2000);
    CHECK(s.run("GET text").rfind("!", 0) == 0 && s.db->last_error().status == DbStatus::Closed);
  }
  {
    FakeRedis server;
    Session s(&server);
    server.drop = true;
    CHECK(s.run("GET text").rfind("!", 0) == 0 && s.db->last_error().status == DbStatus::ConnectionLost && !s.db->is_open());
  }
  {
    FakeRedis server;
    Session s(&server);
    server.canned["GET text"] = "HTTP/1.1 400 Bad Request\r\n";
    CHECK(s.run("GET text").rfind("!", 0) == 0 && s.db->last_error().status == DbStatus::Protocol && !s.db->is_open());
  }
  {   // over the limit: refused, and the connection goes on
    FakeRedis server;
    Session s(&server, [](ConnectionOptions& o) { o.max_result_bytes = 4096; });
    CHECK(s.run("GET big").rfind("!", 0) == 0 && s.db->last_error().status == DbStatus::TooLarge && s.db->is_open());
    SAME(s.run("GET text"), "value|hello");
  }
  // The server's bytes cut at every place and with every bit flipped: an error or some answer, and nothing left behind.
  auto conversation = [](std::function<void(PairStream&)> bend) {
    FakeRedis server;
    Session s(&server, [](ConnectionOptions& o) { o.query_timeout_ms = o.connect_timeout_ms = 200; o.max_result_bytes = 1 << 16; }, bend);
    if (s.status != DbStatus::Ok) return server.out.size();
    const char* commands[] = {"HGETALL hash", "ZRANGE zset 0 -1 WITHSCORES", "SCAN 0", "INFO", "GET hash"};
    for (const char* c : commands) s.run(c);
    DbObjectList list(s.a);
    (void)s.db->list_objects(DbObjectKind::Database, DbScope(), &list);
    return server.out.size();
  };
  const size_t size = conversation({});
  CHECK(size > 500);
  for (size_t cut = 0; cut < size; ++cut) conversation([&](PairStream& p) { p.cut = cut; });
  for (size_t bit = 0; bit < size * 8; ++bit) conversation([&](PairStream& p) { p.flip = bit; });
  // Memory runs out at every place.
  for (long long budget = 0; budget < 400; ++budget) {
    FakeRedis server;
    TestAllocator a;
    {
      ConnectionOptions o(a);
      DbError e(a);
      UniquePointer<IConnection> db;
      UniquePointer<PairStream> stream = UniquePointer<PairStream>::make(a, &server);
      a.budget = budget;
      if (RedisConnection::login(a, o, UniquePointer<stream::IStream>(util::move(stream)), false, &db, &e) == DbStatus::Ok) {
        UniquePointer<IResultSet> rows;
        (void)db->execute("HGETALL hash\nXRANGE s - +\nSCAN 0", &rows);
        DbObjectList list(a);
        (void)db->list_objects(DbObjectKind::Entry, DbScope(), &list);
        (void)db->list_objects(DbObjectKind::Database, DbScope(), &list);
      }
    }
    CHECK(a.live == 0);
  }
}

static void test_catalog() {
  FakeRedis server;
  Session s(&server);
  const DbCatalogShape shape = s.db->catalog_shape();
  CHECK(shape.databases && !shape.schemas && !shape.cross_database && shape.objects.size() == 1 && shape.objects[0] == DbObjectKind::Entry && shape.table_parts.empty());
  DbObjectList list(s.a);
  CHECK(s.db->list_objects(DbObjectKind::Database, DbScope(), &list) == DbStatus::Ok && list.count() == 16);
  CHECK(list[0].name.view().equals("0") && list[0].detail.view().equals("8 keys") && list[3].detail.view().equals("1 key") && list[15].name.view().equals("15") && list[15].detail.view().equals("empty"));
  server.managed = true;
  CHECK(s.db->list_objects(DbObjectKind::Database, DbScope(), &list) == DbStatus::Ok && list.count() == 2 && list[1].name.view().equals("3"));

  CHECK(s.db->list_objects(DbObjectKind::Entry, DbScope(), &list) == DbStatus::Ok && s.db->messages().empty());
  std::string names;
  for (const DbObject& o : list) names += str(o.name.view()) + ":" + str(o.detail.view()) + ";", CHECK(o.kind == DbObjectKind::Entry);
  SAME(names, "doc:ReJSON-RL;hash:hash;list:list;odd \"key\"\n:string;set:set;stream:stream;text:string;zset:zset;");
  const struct {
    const char* key;
    const char* statement;
  } statements[] = {{"text", "GET text"}, {"list", "LRANGE list 0 49"}, {"hash", "HGETALL hash"}, {"set", "SMEMBERS set"}, {"zset", "ZRANGE zset 0 49 WITHSCORES"},
                    {"stream", "XRANGE stream - + COUNT 50"}, {"odd \"key\"\n", "GET \"odd \\\"key\\\"\\n\""}, {"doc", "JSON.GET doc"}, {"new one", "TYPE \"new one\""}, {"?", "TYPE \"?\""}};
  for (const auto& c : statements) {
    DbScope scope;
    scope.object = c.key;
    String out(s.a);
    CHECK(s.db->select_statement(DbObjectKind::Entry, scope, 50, &out));
    SAME(str(out.view()), c.statement);
  }
  DbScope scope;
  scope.object = "list";
  String out(s.a);
  CHECK(s.db->select_statement(DbObjectKind::Entry, scope, 0, &out) && out.view().equals("LRANGE list 0 0") && !s.db->select_statement(DbObjectKind::Table, scope, 1, &out));
  scope.database = "3";
  CHECK(s.db->list_objects(DbObjectKind::Entry, scope, &list) == DbStatus::NotSupported && list.count() == 0);
  CHECK(s.db->use_database("3") == DbStatus::Ok && server.database == 3 && s.db->list_objects(DbObjectKind::Entry, scope, &list) == DbStatus::Ok && list.count() == 8);
  CHECK(s.db->use_database("x") == DbStatus::InvalidArgument && s.db->use_database("99") == DbStatus::Server && s.db->use_database("-1") == DbStatus::InvalidArgument && server.database == 3);
  CHECK(s.db->list_objects(DbObjectKind::Table, scope, &list) == DbStatus::NotSupported);
  SAME(s.run("SELECT 5"), "value|OK");
  String database(s.a), schema(s.a);
  CHECK(s.db->current_scope(&database, &schema) == DbStatus::Ok && database.view().equals("5"));
  CHECK(s.db->select_statement(DbObjectKind::Entry, scope, 5, &out) && out.view().equals("TYPE list"));   // (what was seen in another database does not count)

  server.many_keys = 25000;
  CHECK(s.db->list_objects(DbObjectKind::Entry, DbScope(), &list) == DbStatus::Ok && list.count() == RedisConnection::kMaxListedKeys && s.db->messages().contains(StringView("only 10000")));
  CHECK(list[0].name.view().equals("k100000") && list[9999].name.view().equals("k109999") && list[9999].detail.view().equals("string"));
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
  FakeRedis server;
  bool probe = false, tls_works = true;
  int handshakes = 0;
  uint16_t port = 0;
  TlsMode tls = TlsMode::Disable;
};

static void test_driver() {
  TestAllocator a;
  {
    RedisDriver driver(a);
    CHECK(str(driver.name()) == "redis" && str(driver.display_name()) == "Redis / Valkey" && driver.default_port() == 6379 && !driver.login_fields().user_required && driver.login_fields().usual_user[0] == 0);
    CHECK(driver.handles_scheme("redis") && driver.handles_scheme("valkey") && driver.handles_scheme("rediss") && !driver.handles_scheme("postgres"));
    const struct {
      const char* url;
      int handshakes;
      TlsMode tls;
    } cases[] = {{"redis://h", 0, TlsMode::Disable}, {"redis://h?sslmode=disable", 0, TlsMode::Disable}, {"redis://h?sslmode=require", 1, TlsMode::Require},
                 {"valkey://h:7000?sslmode=no-verify", 1, TlsMode::RequireUnverified}, {"rediss://h", 1, TlsMode::Require}, {"rediss://h?sslmode=no-verify", 1, TlsMode::RequireUnverified}};
    for (const auto& c : cases) {
      FakeTransport t(a);
      ConnectionOptions o(a);
      UniquePointer<IConnection> db;
      DbError e(a);
      CHECK(parse_database_url(c.url, &o, &e) && driver.handles_scheme(o.driver.view()) && driver.connect(o, t, &db, &e) == DbStatus::Ok && db->encrypted() == (c.handshakes != 0));
      CHECK(!t.probe && t.handshakes == c.handshakes && t.tls == c.tls && t.port == (o.port ? 7000 : 6379));
    }
    FakeTransport t(a);
    t.tls_works = false;
    ConnectionOptions o(a);
    UniquePointer<IConnection> db;
    CHECK(driver.connect(o, t, &db, nullptr) == DbStatus::InvalidArgument);
    CHECK(parse_database_url("rediss://h", &o) && driver.connect(o, t, &db, nullptr) == DbStatus::TlsFailed && !db && t.server.log.empty());
  }
  CHECK(a.live == 0);
}

int main() {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  test_command_lines();
  test_protocol();
  test_tables();
  test_logins();
  test_commands();
  test_transactions();
  test_trouble();
  test_catalog();
  test_driver();
  if (g_failed) printf("%d checks failed\n", g_failed);
  else printf("RedisTest: all tests passed\n");
  return g_failed ? 1 : 0;
}
