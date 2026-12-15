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
// A pretend Redis server for the host tests, written from the protocol description (RESP2 and RESP3): it takes the client's bytes (feed()) and produces the bytes
// the server would answer (out). It has a few keys of every type in database 0, logins (none, a password, a user and a password), transactions, servers from
// before HELLO, and ways of misbehaving (silent, hanging up, speaking nonsense).
#pragma once
#include <stdint.h>
#include <map>
#include <string>
#include <vector>

typedef std::string Bytes;
typedef std::vector<std::string> Words;

inline Bytes r_status(const Bytes& s) { return "+" + s + "\r\n"; }
inline Bytes r_error(const Bytes& s) { return "-" + s + "\r\n"; }
inline Bytes r_int(long long n) { return ":" + std::to_string(n) + "\r\n"; }
inline Bytes r_bulk(const Bytes& s) { return "$" + std::to_string(s.size()) + "\r\n" + s + "\r\n"; }
inline Bytes r_list(const std::vector<Bytes>& items, char type = '*') {
  Bytes b = std::string(1, type) + std::to_string(type == '%' ? items.size() / 2 : items.size()) + "\r\n";
  for (const Bytes& i : items) b += i;
  return b;
}
inline Bytes r_bulks(const Words& words, char type = '*') {
  std::vector<Bytes> items;
  for (const Bytes& w : words) items.push_back(r_bulk(w));
  return r_list(items, type);
}

struct FakeRedis {
  bool old = false;              // does not know HELLO (Redis 5)
  std::string user, password;    // what a login needs (a user: ACL)
  bool silent = false;           // answers nothing
  bool drop = false;             // the connection ends instead of an answer
  bool managed = false;          // refuses CONFIG
  int pushes = 0;                // so many push messages go out before each answer
  std::map<std::string, Bytes> canned;   // answers to whole commands ("GET x")
  int many_keys = 0;             // SCAN pretends there are so many

  Bytes in, out;
  bool dropped = false, logged_in = false, queueing = false;
  int protocol = 2, database = 0;
  std::string client_name;
  std::vector<Words> log;
  std::vector<Words> queue;

  std::string last() const { return log.empty() ? "" : join(log.back()); }
  static std::string join(const Words& w) {
    std::string s;
    for (const std::string& x : w) s += (s.empty() ? "" : " ") + x;
    return s;
  }

  void feed(const uint8_t* data, size_t size) {
    in.append(reinterpret_cast<const char*>(data), size);
    size_t at = 0;
    for (;;) {
      Words words;
      const size_t start = at;
      if (!take(&at, &words)) {
        in.erase(0, start);
        return;
      }
      log.push_back(words);
      if (silent || dropped) continue;
      if (drop) {
        dropped = true;
        continue;
      }
      for (int i = 0; i < pushes; ++i) out += ">2\r\n" + r_bulk("invalidate") + "*1\r\n" + r_bulk("some key");
      out += answer(words);
    }
  }

  // One "*2\r\n$3\r\nGET\r\n$1\r\nx\r\n" from in[*at]. False when it is not all there.
  bool take(size_t* at, Words* words) {
    long long count = 0;
    if (!number(at, '*', &count)) return false;
    for (long long i = 0; i < count; ++i) {
      long long size = 0;
      if (!number(at, '$', &size) || in.size() < *at + size_t(size) + 2) return false;
      words->push_back(in.substr(*at, size_t(size)));
      *at += size_t(size) + 2;
    }
    return true;
  }
  bool number(size_t* at, char type, long long* n) {
    const size_t end = in.find("\r\n", *at);
    if (end == std::string::npos || in[*at] != type) return false;
    *n = atoll(in.substr(*at + 1, end - *at - 1).c_str());
    *at = end + 2;
    return true;
  }

  static std::string upper(std::string s) {
    for (char& c : s) c = char(toupper(c));
    return s;
  }

  Bytes pairs(const Words& words) const { return r_bulks(words, protocol == 3 ? '%' : '*'); }
  Bytes text(const Bytes& s) const { return protocol == 3 ? "=" + std::to_string(s.size() + 4) + "\r\ntxt:" + s + "\r\n" : r_bulk(s); }
  Bytes score(const std::string& s) const { return protocol == 3 ? "," + s + "\r\n" : r_bulk(s); }
  Bytes scored(const Words& words) const {
    std::vector<Bytes> items;
    for (size_t i = 0; i < words.size(); i += 2) {
      if (protocol == 3) items.push_back(r_list({r_bulk(words[i]), score(words[i + 1])}));
      else items.push_back(r_bulk(words[i])), items.push_back(r_bulk(words[i + 1]));
    }
    return r_list(items);
  }
  Bytes null() const { return protocol == 3 ? "_\r\n" : "$-1\r\n"; }

  Bytes login(const std::string& u, const std::string& p) {
    if (password.empty()) return old ? r_error("ERR Client sent AUTH, but no password is set") : r_status("OK");
    if (u != (user.empty() ? "default" : user) || p != password) return old ? r_error("ERR invalid password") : r_error("WRONGPASS invalid username-password pair or user is disabled.");
    logged_in = true;
    return r_status("OK");
  }

  Bytes answer(const Words& w) {
    const std::string c = upper(w[0]);
    const std::string whole = join(w);
    if (c == "HELLO" && !old) {
      if (w.size() >= 5 && upper(w[2]) == "AUTH") {
        const Bytes a = login(w[3], w[4]);
        if (a[0] == '-') return a;
      }
      if (!password.empty() && !logged_in) return r_error("NOAUTH HELLO must be called with the client already authenticated, otherwise the HELLO <proto> AUTH <user> <pass> option can be used");
      protocol = atoi(w[1].c_str());
      return r_list({r_bulk("server"), r_bulk("redis"), r_bulk("version"), r_bulk("7.4.1"), r_bulk("proto"), r_int(protocol), r_bulk("id"), r_int(7), r_bulk("mode"), r_bulk("standalone"),
                     r_bulk("role"), r_bulk("master"), r_bulk("modules"), "*0\r\n"}, protocol == 3 ? '%' : '*');
    }
    if (c == "HELLO") {   // (a command that is not known is refused before anybody asks who is there)
      const auto refusal = canned.find(whole);
      return refusal != canned.end() ? refusal->second : r_error("ERR unknown command `HELLO`, with args beginning with: `3`, ");
    }
    if (c == "AUTH") return w.size() == 2 ? login("default", w[1]) : old ? r_error("ERR wrong number of arguments for 'auth' command") : login(w[1], w[2]);
    if (!password.empty() && !logged_in) return r_error("NOAUTH Authentication required.");
    if (queueing && c != "EXEC" && c != "DISCARD" && c != "MULTI" && c != "RESET" && c != "QUIT") {
      queue.push_back(w);
      return r_status("QUEUED");
    }
    const auto found = canned.find(whole);
    if (found != canned.end()) return found->second;
    if (c == "CLIENT" && w.size() == 3 && upper(w[1]) == "SETNAME") {
      client_name = w[2];
      return r_status("OK");
    }
    if (c == "SELECT") {
      if (atoi(w[1].c_str()) >= 16) return r_error("ERR DB index is out of range");
      database = atoi(w[1].c_str());
      return r_status("OK");
    }
    if (c == "PING") return r_status("PONG");
    if (c == "MULTI") {
      if (queueing) return r_error("ERR MULTI calls can not be nested");
      queueing = true;
      queue.clear();
      return r_status("OK");
    }
    if (c == "DISCARD" || c == "EXEC") {
      if (!queueing) return r_error("ERR " + c + " without MULTI");
      queueing = false;
      if (c == "DISCARD") return r_status("OK");
      std::vector<Bytes> answers;
      for (const Words& q : queue) answers.push_back(answer(q));
      return r_list(answers);
    }
    if (c == "INFO") {
      if (w.size() > 1 && w[1] == "keyspace") return text("# Keyspace\r\ndb0:keys=8,expires=0,avg_ttl=0\r\ndb3:keys=1,expires=1,avg_ttl=500\r\n");
      return text("# Server\r\nredis_version:5.0.14\r\nprocess_id:1\r\n\r\n# Memory\r\nused_memory:1048576\r\nmaxmemory_policy:noeviction\r\n");
    }
    if (c == "CONFIG") {
      if (managed) return r_error("ERR unknown command 'CONFIG', with args beginning with: 'GET'");
      return pairs(w[2] == "databases" ? Words{"databases", "16"} : Words{"maxmemory", "0", "maxclients", "10000"});
    }
    if (c == "SCAN") {
      if (many_keys) {
        const int from = atoi(w[1].c_str()), to = std::min(from + 1000, many_keys);
        Words keys;
        for (int i = from; i < to; ++i) keys.push_back("k" + std::to_string(100000 + i));
        return r_list({r_bulk(to == many_keys ? "0" : std::to_string(to)), r_bulks(keys)});
      }
      if (w[1] == "0") return r_list({r_bulk("17"), r_bulks({"stream", "text", "hash", "odd \"key\"\n"})});
      return r_list({r_bulk("0"), r_bulks({"list", "set", "zset", "text", "gone", "doc"})});
    }
    if (c == "TYPE") {
      static const std::map<std::string, std::string> kTypes = {{"text", "string"}, {"hash", "hash"}, {"list", "list"}, {"set", "set"}, {"zset", "zset"}, {"stream", "stream"}, {"odd \"key\"\n", "string"}, {"doc", "ReJSON-RL"}};
      const auto t = kTypes.find(w[1]);
      return r_status(many_keys ? "string" : t == kTypes.end() ? "none" : t->second);
    }
    if (c == "GET") {
      if (w[1] == "text") return r_bulk("hello");
      if (w[1] == "binary") return r_bulk(Bytes("\x00\xff\"a\\", 5));
      if (w[1] == "hash") return r_error("WRONGTYPE Operation against a key holding the wrong kind of value");
      if (w[1] == "big") return r_bulk(Bytes(100000, 'x'));
      return null();
    }
    if (c == "SET") return r_status("OK");
    if (c == "DEL") return r_int((long long)(w.size()) - 1);
    if (c == "HGETALL") return pairs({"name", "Ada", "born", "1815"});
    if (c == "LRANGE") return r_bulks({"one", "two", "three"});
    if (c == "SMEMBERS") return r_bulks({"a", "b"}, protocol == 3 ? '~' : '*');
    if (c == "ZRANGE") return upper(w.back()) == "WITHSCORES" ? scored({"ann", "1", "bob", "2.5"}) : r_bulks({"ann", "bob"});
    if (c == "ECHO") return r_bulk(w[1]);
    if (c == "ARGS") return r_bulks(Words(w.begin() + 1, w.end()));
    if (c == "QUIT") {
      dropped = true;
      return r_status("OK");
    }
    if (c == "RESET") {
      database = 0;
      queueing = false;
      return r_status("RESET");
    }
    return r_error("ERR unknown command '" + w[0] + "', with args beginning with: ");
  }
};
