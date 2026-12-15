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
// A pretend MongoDB server for the host tests, written from the descriptions of OP_MSG, BSON and the commands: it takes the client's bytes (feed()) and produces the
// bytes the server would answer (out). It has its own small BSON writer and reader, so that a mistake in the driver's is not made twice. Documents are lists that the
// test fills in; filters are not applied. Every command is logged as text.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <string>
#include <utility>
#include <vector>

typedef std::string Bytes;

// --- Writing BSON
struct BVal {
  uint8_t type;
  Bytes bytes;
};
inline Bytes le(uint64_t v, int n) {
  Bytes b;
  for (int i = 0; i < n; ++i) b += char(v >> (8 * i));
  return b;
}
typedef std::vector<std::pair<std::string, BVal>> BFields;
inline Bytes bdoc(const BFields& fields) {
  Bytes b;
  for (const auto& f : fields) b += Bytes(1, char(f.second.type)) + f.first + '\0' + f.second.bytes;
  return le(b.size() + 5, 4) + b + '\0';
}
inline BVal bi(int32_t v) { return {0x10, le(uint32_t(v), 4)}; }
inline BVal bl(int64_t v) { return {0x12, le(uint64_t(v), 8)}; }
inline BVal bdate(int64_t v) { return {0x09, le(uint64_t(v), 8)}; }
inline BVal bb(bool v) { return {0x08, le(v, 1)}; }
inline BVal bnull() { return {0x0A, ""}; }
inline BVal bd(double v) {
  uint64_t u;
  memcpy(&u, &v, 8);
  return {0x01, le(u, 8)};
}
inline BVal bs(const std::string& s, uint8_t type = 0x02) { return {type, le(s.size() + 1, 4) + s + '\0'}; }
inline BVal bbin(const Bytes& s, uint8_t kind = 0) { return {0x05, le(s.size(), 4) + char(kind) + s}; }
inline BVal bo(const BFields& f) { return {0x03, bdoc(f)}; }
inline BVal braw(const Bytes& document) { return {0x03, document}; }
inline BVal ba(const std::vector<BVal>& items) {
  BFields f;
  for (size_t i = 0; i < items.size(); ++i) f.push_back({std::to_string(i), items[i]});
  return {0x04, bdoc(f)};
}
inline BVal boid(const Bytes& b) { return {0x07, b}; }

// --- Reading it: as text that shows the types: 1, 1L, 1.5d, 'text', oid(..), ...
inline uint64_t ule(const Bytes& b, size_t at, int n) {
  uint64_t v = 0;
  for (int i = 0; i < n; ++i) v |= uint64_t(uint8_t(b.at(at + i))) << (8 * i);
  return v;
}
inline std::string hexed(const Bytes& b) {
  std::string s;
  char t[3];
  for (const char c : b) snprintf(t, 3, "%02x", uint8_t(c)), s += t;
  return s;
}
inline std::string btext(const Bytes& d, bool array = false, size_t base = 0, size_t* used = nullptr);
inline std::string bvalue(uint8_t type, const Bytes& d, size_t* at) {
  auto take = [&](size_t n) {
    const Bytes b = d.substr(*at, n);
    if (b.size() != n) throw std::string("cut short");
    *at += n;
    return b;
  };
  auto text = [&] {
    const size_t n = ule(take(4), 0, 4);
    const Bytes b = take(n);
    if (b.empty() || b.back() != 0) throw std::string("text without its end");
    return b.substr(0, n - 1);
  };
  auto cstring = [&] {
    const size_t end = d.find('\0', *at);
    const Bytes b = d.substr(*at, end - *at);
    *at = end + 1;
    return b;
  };
  switch (type) {
    case 0x01: {
      const uint64_t u = ule(take(8), 0, 8);
      double v;
      memcpy(&v, &u, 8);
      char b[40];
      snprintf(b, sizeof b, "%.17gd", v);
      return b;
    }
    case 0x02: return "'" + text() + "'";
    case 0x03: case 0x04: {
      size_t used = 0;
      const std::string s = btext(d, type == 4, *at, &used);
      *at += used;
      return s;
    }
    case 0x05: {
      const size_t n = ule(take(4), 0, 4);
      const uint8_t kind = uint8_t(take(1)[0]);
      return "bin" + std::to_string(kind) + "(" + hexed(take(n)) + ")";
    }
    case 0x06: return "undefined";
    case 0x07: return "oid(" + hexed(take(12)) + ")";
    case 0x08: return take(1)[0] ? "true" : "false";
    case 0x09: return "date(" + std::to_string(int64_t(ule(take(8), 0, 8))) + ")";
    case 0x0A: return "null";
    case 0x0B: {
      const std::string p = cstring();
      return "/" + p + "/" + cstring();
    }
    case 0x0C: {
      const std::string p = text();
      return "dbpointer(" + p + "," + hexed(take(12)) + ")";
    }
    case 0x0D: return "code(" + text() + ")";
    case 0x0E: return "symbol(" + text() + ")";
    case 0x0F: {
      const size_t from = *at, n = ule(take(4), 0, 4);
      const std::string c = text();
      size_t used = 0;
      const std::string s = btext(d, false, *at, &used);
      *at += used;
      if (*at - from != n) throw std::string("code with a wrong length");
      return "code(" + c + "," + s + ")";
    }
    case 0x10: return std::to_string(int32_t(ule(take(4), 0, 4)));
    case 0x11: {
      const uint64_t v = ule(take(8), 0, 8);
      return "ts(" + std::to_string(v >> 32) + "," + std::to_string(uint32_t(v)) + ")";
    }
    case 0x12: return std::to_string(int64_t(ule(take(8), 0, 8))) + "L";
    case 0x13: return "dec(" + hexed(take(16)) + ")";
    case 0xFF: return "minkey";
    case 0x7F: return "maxkey";
  }
  throw std::string("unknown type");
}
inline std::string btext(const Bytes& d, bool array, size_t base, size_t* used) {
  const size_t size = ule(d, base, 4);
  if (size < 5 || base + size > d.size() || d[base + size - 1] != 0) throw std::string("bad size");
  std::string s = array ? "[" : "{";
  size_t at = base + 4;
  for (int i = 0; d.at(at) != 0; ++i) {
    const uint8_t type = uint8_t(d[at++]);
    const size_t end = d.find('\0', at);
    const std::string name = d.substr(at, end - at);
    at = end + 1;
    if (array && name != std::to_string(i)) throw std::string("wrong index");
    s += (i ? "," : "") + (array ? "" : name + ":") + bvalue(type, d, &at);
  }
  if (at != base + size - 1) throw std::string("wrong size");
  if (used) *used = size;
  return s + (array ? "]" : "}");
}

struct FakeMongo {
  // How it is
  bool old = false;                  // knows isMaster but not hello
  int wire = 21;
  bool secondary = false, checksum = false, silent = false, drop = false;
  int bad_response = 0;              // what is added to responseTo
  std::string need_user, user_db = "admin";
  bool sha256 = true;                // the user has SCRAM-SHA-256
  bool long_login = false;           // does not know skipEmptyExchange
  bool unauthorized = false;         // the user may not list databases, nor see more of collections than their names
  size_t batch = 101;
  std::map<std::string, std::vector<Bytes>> collections;   // "db.name" -> documents; also "db.$cmd.listCollections", "db.$cmd.listIndexes.name"
  std::map<std::string, Bytes> canned;                     // the command's name -> the whole answer

  // What happened
  Bytes in, out;
  bool dropped = false, logged_in = false;
  std::vector<std::string> log;
  std::string problem;
  struct Cursor {
    std::string ns;
    std::vector<Bytes> rest;
  };
  std::map<int64_t, Cursor> cursors;
  int64_t next_cursor = 0x1234567800LL;
  int login_step = 0;

  std::string last() const { return log.empty() ? "" : log.back(); }

  static Bytes ok(BFields f) {
    f.push_back({"ok", bd(1)});
    return bdoc(f);
  }
  static Bytes fail(int code, const std::string& name, const std::string& text) { return bdoc({{"ok", bd(0)}, {"errmsg", bs(text)}, {"code", bi(code)}, {"codeName", bs(name)}}); }

  void feed(const uint8_t* data, size_t size) {
    in.append(reinterpret_cast<const char*>(data), size);
    while (in.size() >= 16 && in.size() >= ule(in, 0, 4)) {
      const Bytes m = in.substr(0, ule(in, 0, 4));
      in.erase(0, m.size());
      std::string text;
      try {
        if (ule(m, 12, 4) != 2013 || ule(m, 16, 4) != 0 || m[20] != 0) throw std::string("not an OP_MSG with one section");
        size_t used = 0;
        text = btext(m, false, 21, &used);
        if (21 + used != m.size()) throw std::string("more than one section");
      } catch (const std::string& e) {
        problem = e;
      } catch (const std::exception& e) {
        problem = e.what();
      }
      log.push_back(text);
      if (!problem.empty()) dropped = true;
      if (silent || dropped) continue;
      if (drop) {
        dropped = true;
        continue;
      }
      const Bytes answer_ = answer(text);
      Bytes body = le(checksum ? 1 : 0, 4) + '\0' + answer_ + (checksum ? "\1\2\3\4" : "");
      out += le(16 + body.size(), 4) + le(777, 4) + le(uint32_t(ule(m, 4, 4) + bad_response), 4) + le(2013, 4) + body;
    }
  }

  // The value of a field at the outermost level, as it is in the text.
  static std::string field(const std::string& text, const std::string& name) {
    int depth = 0;
    bool quoted = false;
    for (size_t i = 0; i < text.size(); ++i) {
      if (text[i] == '\'') quoted = !quoted;
      if (quoted) continue;
      if (text[i] == '{' || text[i] == '[' || text[i] == '(') ++depth;
      if (text[i] == '}' || text[i] == ']' || text[i] == ')') --depth;
      if (depth != 1 || (text[i] != '{' && text[i] != ',') || text.compare(i + 1, name.size() + 1, name + ":") != 0) continue;
      const size_t from = i + name.size() + 2;
      int d = 1;
      bool q = false;
      size_t end = from;
      for (; end < text.size(); ++end) {
        const char c = text[end];
        if (c == '\'') q = !q;
        if (q) continue;
        if (c == '{' || c == '[' || c == '(') ++d;
        if ((c == '}' || c == ']' || c == ')') && --d == 0) break;
        if (c == ',' && d == 1) break;
      }
      std::string v = text.substr(from, end - from);
      if (v.size() >= 2 && v[0] == '\'') v = v.substr(1, v.size() - 2);
      return v;
    }
    return "";
  }

  Bytes list(const std::string& ns, std::vector<Bytes> documents, size_t first) {
    std::vector<BVal> batch_;
    for (size_t i = 0; i < documents.size() && i < first; ++i) batch_.push_back(braw(documents[i]));
    int64_t id = 0;
    if (documents.size() > first) {
      id = ++next_cursor;
      cursors[id] = Cursor{ns, std::vector<Bytes>(documents.begin() + first, documents.end())};
    }
    return ok({{"cursor", bo({{"firstBatch", ba(batch_)}, {"id", bl(id)}, {"ns", bs(ns)}})}});
  }

  Bytes hello(const std::string& text) {
    BFields f = {{secondary ? "secondary" : old ? "ismaster" : "isWritablePrimary", bb(true)}, {"maxBsonObjectSize", bi(16777216)}, {"maxMessageSizeBytes", bi(48000000)}, {"localTime", bdate(1714979289123LL)},
                 {"minWireVersion", bi(0)}, {"maxWireVersion", bi(wire)}};
    if (secondary) f.push_back({"setName", bs("rs0")});
    const std::string who = field(text, "saslSupportedMechs");
    if (who == user_db + "." + need_user && !need_user.empty()) f.push_back({"saslSupportedMechs", ba(sha256 ? std::vector<BVal>{bs("SCRAM-SHA-1"), bs("SCRAM-SHA-256")} : std::vector<BVal>{bs("SCRAM-SHA-1")})});
    return ok(f);
  }

  // The messages of the logins of "ann" with the password "pencil", computed with Python's hashlib and hmac for the client nonce of the bytes 0 to 23.
  Bytes sasl(const std::string& name, const std::string& text) {
    static const char* const kFirst = "n,,n=ann,r=AAECAwQFBgcICQoLDA0ODxAREhMUFRYX";
    static const char* const kServer[2] = {"r=AAECAwQFBgcICQoLDA0ODxAREhMUFRYXSrvNonce,s=AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGw==,i=4096", "r=AAECAwQFBgcICQoLDA0ODxAREhMUFRYXSrvNonce,s=EBESExQVFhcYGRobHB0eHw==,i=10000"};
    static const char* const kFinal[2] = {"c=biws,r=AAECAwQFBgcICQoLDA0ODxAREhMUFRYXSrvNonce,p=ju21bfEzK6aRpGrNfyCIVulu0d6yB0pTQGvmllf3Zw0=", "c=biws,r=AAECAwQFBgcICQoLDA0ODxAREhMUFRYXSrvNonce,p=IpSgrkDg01mEeklAm9YH8+9wxhQ="};
    static const char* const kProof[2] = {"v=FzMIJOZG9g0l9/zGpFaPWrpt8ekU5OkXqyuB/MFAfPs=", "v=Nn7X8YeOf0UJu58JFxG+t1g3PPM="};
    const Bytes refused = fail(18, "AuthenticationFailed", "Authentication failed.");
    const std::string payload = field(text, "payload");
    auto is = [&](const char* wanted) { return payload == "bin0(" + hexed(wanted) + ")"; };
    const int way = sha256 ? 0 : 1;
    auto reply = [&](const std::string& p, bool done) { return ok({{"conversationId", bi(7)}, {"done", bb(done)}, {"payload", bbin(p)}}); };
    if (name == "saslStart") {
      login_step = 0;
      if (field(text, "$db") != user_db || field(text, "mechanism") != (sha256 ? "SCRAM-SHA-256" : "SCRAM-SHA-1") || !is(kFirst)) return refused;
      login_step = 1;
      return reply(kServer[way], false);
    }
    if (field(text, "conversationId") != "7") return refused;
    if (login_step == 1 && is(kFinal[way])) {
      login_step = 2;
      logged_in = !long_login;
      return reply(kProof[way], logged_in);
    }
    if (login_step == 2 && payload == "bin0()") {
      logged_in = true;
      return reply("", true);
    }
    return refused;
  }

  Bytes answer(const std::string& text) {
    const std::string name = text.substr(1, text.find(':') - 1), db = field(text, "$db"), target = field(text, name);
    if (name == "hello" && old) return fail(59, "CommandNotFound", "no such command: 'hello'");
    if (name == "hello" || name == "isMaster") return hello(text);
    if (name == "saslStart" || name == "saslContinue") return sasl(name, text);
    if (name == "buildInfo") return ok({{"version", bs("7.0.12")}, {"gitVersion", bs("x")}});
    if (!need_user.empty() && !logged_in) return fail(13, "Unauthorized", "command " + name + " requires authentication");
    if (canned.count(name)) return canned[name];
    if (name == "ping") return ok({});
    if (name == "getMore") {
      const int64_t id = atoll(target.c_str());
      if (!cursors.count(id) || cursors[id].ns != db + "." + field(text, "collection")) return fail(43, "CursorNotFound", "cursor id not found");
      Cursor& c = cursors[id];
      std::vector<BVal> next;
      size_t n = 0;
      for (; n < c.rest.size() && n < batch; ++n) next.push_back(braw(c.rest[n]));
      const std::string ns = c.ns;
      c.rest.erase(c.rest.begin(), c.rest.begin() + n);
      const bool done = c.rest.empty();
      if (done) cursors.erase(id);
      return ok({{"cursor", bo({{"nextBatch", ba(next)}, {"id", bl(done ? 0 : id)}, {"ns", bs(ns)}})}});
    }
    if (name == "killCursors") {
      const std::string id = field(text, "cursors");
      cursors.erase(atoll(id.c_str() + 1));
      return ok({{"cursorsKilled", ba({})}});
    }
    if (name == "listCollections" && unauthorized && field(text, "nameOnly") != "true") return fail(13, "Unauthorized", "not authorized on " + db + " to execute command");
    if (name == "listDatabases" && unauthorized) return fail(13, "Unauthorized", "not authorized on admin to execute command");
    if (name == "listCollections") {
      std::vector<Bytes> found = collections[db + ".$cmd.listCollections"];
      const std::string filter = field(text, "filter");
      if (!filter.empty()) {   // (only by name)
        std::vector<Bytes> some;
        for (const Bytes& d : found)
          if (field(btext(d), "name") == field(filter, "name")) some.push_back(d);
        found = some;
      }
      return list(db + ".$cmd.listCollections", found, batch);
    }
    if (name == "listIndexes") {
      if (target == "view") return fail(166, "CommandNotSupportedOnView", "Namespace is a view, not a collection");
      if (!collections.count(db + "." + target)) return fail(26, "NamespaceNotFound", "ns does not exist: " + db + "." + target);
      return list(db + ".$cmd.listIndexes." + target, collections[db + ".$cmd.listIndexes." + target], batch);
    }
    if (name == "find" || name == "aggregate") {
      std::vector<Bytes> d = collections[db + "." + target];
      const std::string limit = field(text, "limit");
      if (!limit.empty() && d.size() > size_t(atoll(limit.c_str()))) d.resize(atoll(limit.c_str()));
      return list(db + "." + target, d, batch);
    }
    return fail(59, "CommandNotFound", "no such command: '" + name + "'");
  }
};
