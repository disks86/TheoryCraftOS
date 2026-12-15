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

// A pretend MySQL / MariaDB server for the host tests, written from the protocol documentation: it takes the bytes of each client connection (feed()) and
// produces the bytes a server would answer (out). The greeting, TLS, every login method the driver has, text and prepared statements with canned answers,
// several answers to one command, errors, KILL QUERY from another connection, and the older EOF packets. It does not compute login proofs itself: the expected
// ones are given to it (they come from Python's hashlib, see MySqlTest.cpp). What a client does wrong (sequence numbers, lengths) is written to `complaints`.
#pragma once
#include <string.h>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

typedef std::string Bytes;

inline Bytes le(uint64_t v, int bytes) {
  Bytes s;
  for (int i = 0; i < bytes; ++i) s += char(v >> (8 * i));
  return s;
}
inline Bytes lenenc(uint64_t v) {
  if (v < 251) return le(v, 1);
  if (v < 0x10000) return "\xFC" + le(v, 2);
  if (v < 0x1000000) return "\xFD" + le(v, 3);
  return "\xFE" + le(v, 8);
}
inline Bytes lstr(const Bytes& s) { return lenenc(s.size()) + s; }
inline Bytes z(const Bytes& s) { return s + Bytes(1, '\0'); }

struct FakeColumn {
  std::string name;
  int type;
  int charset = 45;
  uint32_t length = 255;
  int flags = 0;
  int decimals = 0;
};
struct FakeCell {
  bool null = false;
  Bytes text;     // as the text protocol sends it
  Bytes binary;   // as the binary protocol sends it (with its length, where it has one)
  FakeCell() : null(true) {}
  FakeCell(const char* t) : text(t), binary(lstr(t)) {}
  FakeCell(const Bytes& t) : text(t), binary(lstr(t)) {}
  FakeCell(const Bytes& t, const Bytes& b) : text(t), binary(b) {}
};
struct FakeResult {
  int error = 0;
  std::string sqlstate = "HY000", text;   // of the error; `text` is also what an OK says about the statement
  uint64_t affected = 0, insert_id = 0;
  int warnings = 0;
  std::vector<FakeColumn> columns;
  std::vector<std::vector<FakeCell>> rows;
  int error_after_rows = 0;    // an error in place of the packet that ends the rows
  std::string local_infile;    // asks for this file first
  bool hangs = false;          // answers only once it is killed
};
inline FakeResult ok(uint64_t affected = 0, const std::string& info = "", int warnings = 0) {
  FakeResult r;
  r.affected = affected;
  r.text = info;
  r.warnings = warnings;
  return r;
}
inline FakeResult error(int code, const std::string& state, const std::string& text) {
  FakeResult r;
  r.error = code;
  r.sqlstate = state;
  r.text = text;
  return r;
}
inline FakeResult table(const std::vector<std::string>& names, const std::vector<std::vector<FakeCell>>& rows) {
  FakeResult r;
  for (const std::string& n : names) r.columns.push_back({n, 253});
  r.rows = rows;
  return r;
}

struct FakeSession;

struct FakeMySql {
  enum : uint32_t { kConnectWithDb = 8, kProtocol41 = 0x200, kSsl = 0x800, kSecure = 0x8000, kPluginAuth = 0x80000, kAttributes = 0x100000, kLenencAuth = 0x200000, kDeprecateEof = 0x1000000 };
  std::string version = "8.0.36";
  uint32_t capabilities = 0x01FFF7FF & ~0x80u;   // all of it but TLS and LOCAL INFILE
  int charset = 255;
  std::string greeting_plugin = "caching_sha2_password";
  std::string switch_to;                         // asks for this method after the first answer
  Bytes nonce = "ABCDEFGHIJKLMNOPQRST", switch_nonce = "ABCDEFGHIJKLMNOPQRST";
  std::map<std::string, Bytes> proofs;           // what the right answer is, by method
  bool cached = true;                            // caching_sha2_password: the server still knows the password
  Bytes password = "secret", public_key, encrypted_password;
  int login_error = 0;                           // refuses the login with this error
  std::string login_sqlstate = "28000";
  int greeting_error = 0;
  int status = 2;                                // autocommit
  bool silent = false;

  std::map<std::string, std::vector<FakeResult>> answers;                                         // by the SQL text
  std::function<bool(const std::string&, const std::vector<std::string>&, std::vector<FakeResult>*)> answer_hook;
  bool late_kill = false;                        // a KILL comes when its statement is over, and hits the next one
  int deadlock_error = 1213;
  uint32_t next_statement = 1;

  std::vector<std::shared_ptr<FakeSession>> sessions;
  std::vector<std::string> sql_log;              // (without what the driver asks on its own: "DO 0", "SHOW WARNINGS", KILL)
  std::vector<std::string> quiet_log;            // those
  std::vector<std::string> last_params;
  std::vector<std::string> complaints;
  int closed_statements = 0, prepared_statements = 0, pings = 0, quits = 0;
  std::shared_ptr<FakeSession> connect();
};

struct FakeSession {
  FakeMySql& server;
  uint32_t id;
  Bytes in, out;
  bool secure = false, wants_tls = false;
  int sequence = 0;
  Bytes joined;        // the payload so far, when it comes in pieces
  bool ended = false;  // no more bytes will come
  enum class State { Login, FirstAnswer, AfterSwitch, Password, KeyOrPassword, Infile, Ready } state = State::Login;
  std::string method;
  uint32_t capabilities = 0;
  int client_charset = 0;
  std::string user, database, plugin;
  std::map<std::string, std::string> attributes;
  Bytes clear_password_seen;
  bool killed = false, hanging = false;
  int status;
  struct Prepared {
    std::string sql;
    int params;
  };
  std::map<uint32_t, Prepared> statements;
  std::vector<FakeResult> pending;
  size_t pending_at = 0;
  bool pending_binary = false;

  FakeSession(FakeMySql& s, uint32_t i) : server(s), id(i), status(s.status) {
    if (s.silent) return;
    if (s.greeting_error) {   // (before the login errors have no SQLSTATE)
      send("\xFF" + le(s.greeting_error, 2) + "Too many connections");
      ended = true;
      return;
    }
    Bytes g = "\x0A" + z(s.version) + le(id, 4) + s.nonce.substr(0, 8) + Bytes(1, '\0') + le(s.capabilities & 0xFFFF, 2) + le(s.charset, 1) + le(status, 2) + le(s.capabilities >> 16, 2);
    g += s.capabilities & FakeMySql::kPluginAuth ? le(s.nonce.size() + 1, 1) : Bytes(1, '\0');
    g += Bytes(10, '\0') + z(s.nonce.substr(8));
    if (s.capabilities & FakeMySql::kPluginAuth) g += z(s.greeting_plugin);
    send(g);
  }

  // --- Packets
  void raw(const Bytes& b) {
    for (const char c : b) out += secure ? char(c ^ 0x5A) : c;   // ("TLS")
  }
  void send(const Bytes& payload) {
    size_t at = 0;
    for (;;) {
      const size_t n = std::min<size_t>(payload.size() - at, 0xFFFFFF);
      raw(le(n, 3) + le(sequence++ & 255, 1));
      raw(payload.substr(at, n));
      at += n;
      if (n < 0xFFFFFF) return;
    }
  }
  void complain(const std::string& what) { server.complaints.push_back(what); }
  void feed(const uint8_t* data, size_t size) {
    for (size_t i = 0; i < size; ++i) in += secure ? char(data[i] ^ 0x5A) : char(data[i]);
    while (in.size() >= 4 && !ended && !wants_tls) {
      const size_t length = uint8_t(in[0]) | (uint8_t(in[1]) << 8) | (uint8_t(in[2]) << 16);
      if (in.size() < 4 + length) return;
      const int number = uint8_t(in[3]);
      if (state == State::Ready && joined.empty() && number == 0) sequence = 0;
      if (number != (sequence & 255)) complain("sequence number " + std::to_string(number) + " instead of " + std::to_string(sequence & 255));
      sequence = number + 1;
      joined += in.substr(4, length);
      in.erase(0, 4 + length);
      if (length == 0xFFFFFF) continue;
      const Bytes payload = std::move(joined);
      joined.clear();
      handle(payload);
    }
    if (wants_tls && !in.empty()) complain("bytes in the clear after the SSLRequest");
  }

  // --- Reading what the client sent
  struct Reader {
    const Bytes& b;
    size_t at = 0;
    bool bad = false;
    uint64_t num(int n) {
      if (at + n > b.size()) { bad = true; return 0; }
      uint64_t v = 0;
      for (int i = 0; i < n; ++i) v |= uint64_t(uint8_t(b[at + i])) << (8 * i);
      at += n;
      return v;
    }
    uint64_t len() {
      const uint64_t f = num(1);
      return f < 251 ? f : f == 0xFC ? num(2) : f == 0xFD ? num(3) : num(8);
    }
    Bytes bytes(size_t n) {
      if (n > b.size() - at) { bad = true; return ""; }
      at += n;
      return b.substr(at - n, n);
    }
    Bytes text() {
      const size_t e = b.find('\0', at);
      if (e == Bytes::npos) { bad = true; return ""; }
      const Bytes t = b.substr(at, e - at);
      at = e + 1;
      return t;
    }
  };

  void send_ok(const FakeResult& r, bool more, int header = 0) {
    send(Bytes(1, char(header)) + lenenc(r.affected) + lenenc(r.insert_id) + le(status | (more ? 8 : 0), 2) + le(r.warnings, 2) + (r.text.empty() ? "" : lstr(r.text)));
  }
  void send_error(int code, const std::string& state_code, const std::string& text) { send("\xFF" + le(code, 2) + "#" + state_code + text); }
  bool deprecate() const { return capabilities & FakeMySql::kDeprecateEof; }
  void send_eof(int warnings, bool more) { send("\xFE" + le(warnings, 2) + le(status | (more ? 8 : 0), 2)); }

  // --- The login
  void login_done() {
    if (server.login_error) {
      send_error(server.login_error, server.login_sqlstate, "Access denied for user '" + user + "'");
      ended = true;
      return;
    }
    state = State::Ready;
    send_ok(FakeResult(), false);
  }
  void refuse() {
    send_error(1045, "28000", "Access denied for user '" + user + "'@'host' (using password: YES)");
    ended = true;
  }
  void check_answer(const Bytes& answer) {
    if (method == "mysql_clear_password") {
      clear_password_seen = answer;
      return answer == z(server.password) ? login_done() : refuse();
    }
    if (method == "sha256_password") {
      if (answer == Bytes(1, '\0') && server.password.empty()) return login_done();
      if (answer == Bytes(1, '\1')) return send_key();
      clear_password_seen = answer;
      return answer == z(server.password) && secure ? login_done() : refuse();
    }
    if (answer != server.proofs[method]) return refuse();
    if (method == "caching_sha2_password" && !server.password.empty()) {
      if (server.cached) {
        send("\x01\x03");
        return login_done();
      }
      send("\x01\x04");
      state = State::KeyOrPassword;
      return;
    }
    login_done();
  }
  void send_key() {
    send("\x01" + server.public_key);
    state = State::Password;
  }

  void handle(const Bytes& p) {
    Reader r{p};
    switch (state) {
      case State::Login: {
        capabilities = r.num(4);
        r.num(4);
        client_charset = r.num(1);
        if (r.bytes(23) != Bytes(23, '\0')) complain("the filler is not zero");
        if ((capabilities & ~server.capabilities) & ~1u) complain("capabilities the server does not have");
        if ((capabilities & FakeMySql::kSsl) && !secure) {
          if (r.at != p.size()) complain("a long SSLRequest");
          wants_tls = true;
          return;
        }
        user = r.text();
        const Bytes answer = r.bytes(capabilities & FakeMySql::kLenencAuth ? r.len() : r.num(1));
        if (capabilities & FakeMySql::kConnectWithDb) database = r.text();
        if (capabilities & FakeMySql::kPluginAuth) plugin = r.text();
        if (capabilities & FakeMySql::kAttributes) {
          const Bytes all = r.bytes(r.len());
          Reader a{all};
          while (a.at < all.size() && !a.bad) {
            const Bytes key = a.bytes(a.len());
            attributes[key] = a.bytes(a.len());
          }
          if (a.bad) complain("bad connection attributes");
        }
        if (r.bad || r.at != p.size()) complain("a login of the wrong length");
        if (!server.switch_to.empty()) {
          method = server.switch_to;
          state = State::AfterSwitch;
          send(method == "old" ? Bytes("\xFE") : "\xFE" + z(method) + (method == "client_ed25519" ? server.switch_nonce : z(server.switch_nonce)));
          return;
        }
        method = plugin.empty() ? "mysql_native_password" : plugin;
        check_answer(answer);
        return;
      }
      case State::AfterSwitch: return check_answer(p);
      case State::KeyOrPassword:
        if (p == Bytes("\x02")) return send_key();
        clear_password_seen = p;
        return p == z(server.password) && secure ? login_done() : refuse();
      case State::Password: return p == server.encrypted_password ? login_done() : refuse();
      case State::Infile:
        if (!p.empty()) complain("the client sent a file");
        state = State::Ready;
        pending[pending_at].local_infile.clear();
        return go_on();
      default: break;
    }
    if (p.empty()) return complain("an empty command");
    command(uint8_t(p[0]), p.substr(1));
  }

  // --- Commands
  void command(int code, const Bytes& body) {
    Reader r{body};
    switch (code) {
      case 1: server.quits++; ended = true; return;
      case 2:
        if (body == "nowhere") return send_error(1049, "42000", "Unknown database 'nowhere'");
        database = body;
        return send_ok(FakeResult(), false);
      case 14: server.pings++; return send_ok(FakeResult(), false);
      case 3: return run(body, {}, false);
      case 0x16: {
        std::vector<FakeResult> results = find(body, {});
        server.prepared_statements++;
        if (results[0].error == 1064) return send_error(1064, "42000", results[0].text);
        int params = 0;
        bool quoted = false;
        for (const char c : body) {
          if (c == '\'') quoted = !quoted;
          params += c == '?' && !quoted;
        }
        const uint32_t handle = server.next_statement++;
        statements[handle] = {body, params};
        const std::vector<FakeColumn>& columns = results[0].columns;
        send(Bytes(1, '\0') + le(handle, 4) + le(columns.size(), 2) + le(params, 2) + Bytes(1, '\0') + le(0, 2));
        for (int i = 0; i < params; ++i) send_column({"?", 253, 63});
        if (params && !deprecate()) send_eof(0, false);
        for (const FakeColumn& c : columns) send_column(c);
        if (!columns.empty() && !deprecate()) send_eof(0, false);
        return;
      }
      case 0x17: {
        const uint32_t handle = r.num(4);
        if (!statements.count(handle)) return send_error(1243, "HY000", "Unknown prepared statement handler");
        const Prepared statement = statements[handle];
        if (r.num(1) != 0 || r.num(4) != 1) complain("bad execute flags");
        std::vector<std::string> params;
        if (statement.params) {
          const Bytes nulls = r.bytes((statement.params + 7) / 8);
          if (r.num(1) != 1) complain("no parameter types");
          std::vector<int> types;
          for (int i = 0; i < statement.params; ++i) types.push_back(r.num(2));
          for (int i = 0; i < statement.params; ++i) {
            if (r.bad) break;
            if ((uint8_t(nulls[i / 8]) >> (i % 8)) & 1) {
              params.push_back("null");
              continue;
            }
            switch (types[i]) {
              case 1: params.push_back("tiny " + std::to_string(int(r.num(1)))); break;
              case 8: params.push_back("int " + std::to_string(int64_t(r.num(8)))); break;
              case 5: {
                const uint64_t bits = r.num(8);
                double d;
                memcpy(&d, &bits, 8);
                params.push_back("double " + std::to_string(d));
                break;
              }
              case 253: params.push_back("text " + r.bytes(r.len())); break;
              case 252: params.push_back("blob " + r.bytes(r.len())); break;
              default: complain("an unexpected parameter type");
            }
          }
        }
        if (r.bad || r.at != body.size()) complain("an execute of the wrong length");
        return run(statement.sql, params, true);
      }
      case 0x19:
        if (!statements.erase(r.num(4))) complain("closed a statement that is not there");
        server.closed_statements++;
        return;
      default: complain("an unknown command");
    }
  }

  std::vector<FakeResult> find(const std::string& sql, const std::vector<std::string>& params) {
    std::vector<FakeResult> results;
    if (server.answer_hook && server.answer_hook(sql, params, &results)) return results;
    const auto it = server.answers.find(sql);
    if (it != server.answers.end()) return it->second;
    if (sql == "START TRANSACTION" || sql == "COMMIT" || sql == "ROLLBACK") return {ok()};
    if (sql == "SELECT 1") {
      FakeResult one;
      one.columns = {{"1", 8, 63, 2, 0x81}};
      one.rows = {{{"1", le(1, 8)}}};
      return {one};
    }
    return {error(1064, "42000", "You have an error in your SQL syntax near '" + sql + "'")};
  }

  void run(const std::string& sql, const std::vector<std::string>& params, bool binary) {
    if (killed) {
      killed = false;
      server.quiet_log.push_back("hit: " + sql);
      return send_error(1317, "70100", "Query execution was interrupted");
    }
    if (sql.rfind("KILL QUERY ", 0) == 0) {
      server.quiet_log.push_back(sql);
      for (auto& other : server.sessions) {
        if (other->id != std::stoul(sql.substr(11))) continue;
        other->kill();
        return send_ok(FakeResult(), false);
      }
      return send_error(1094, "HY000", "Unknown thread id");
    }
    if (sql == "DO 0") {
      server.quiet_log.push_back(sql);
      return send_ok(FakeResult(), false);
    }
    (sql == "SHOW WARNINGS" ? server.quiet_log : server.sql_log).push_back(sql);
    server.last_params = params;
    if (sql == "START TRANSACTION") status |= 1;
    if (sql == "COMMIT" || sql == "ROLLBACK") status &= ~1;
    pending = find(sql, params);
    pending_at = 0;
    pending_binary = binary;
    go_on();
  }
  void kill() {
    if (hanging && !server.late_kill) {
      hanging = false;
      pending.clear();
      send_error(1317, "70100", "Query execution was interrupted");
    } else {
      killed = true;
      if (!hanging) return;
      hanging = false;   // the answer was on its way already
      pending[pending_at].hangs = false;
      go_on();
    }
  }

  void send_column(const FakeColumn& c) {
    send(lstr("def") + lstr("db") + lstr("t") + lstr("t") + lstr(c.name) + lstr(c.name) + "\x0C" + le(c.charset, 2) + le(c.length, 4) + le(c.type, 1) + le(c.flags, 2) + le(c.decimals, 1) + Bytes(2, '\0'));
  }
  // Sends the pending answers, as far as nothing holds them up.
  void go_on() {
    for (; pending_at < pending.size(); ++pending_at) {
      const FakeResult& r = pending[pending_at];
      const bool more = pending_at + 1 < pending.size();
      if (r.hangs) {
        hanging = true;
        return;
      }
      if (!r.local_infile.empty()) {
        send("\xFB" + r.local_infile);
        state = State::Infile;
        return;
      }
      if (r.error) {
        if (r.error == server.deadlock_error) status &= ~1;
        return send_error(r.error, r.sqlstate, r.text);
      }
      if (r.columns.empty()) {
        send_ok(r, more);
        continue;
      }
      send(lenenc(r.columns.size()));
      for (const FakeColumn& c : r.columns) send_column(c);
      if (!deprecate()) send_eof(0, more);
      for (const auto& row : r.rows) {
        Bytes line;
        if (pending_binary) {
          Bytes nulls((row.size() + 9) / 8, '\0');
          for (size_t i = 0; i < row.size(); ++i)
            if (row[i].null) nulls[(i + 2) / 8] |= char(1 << ((i + 2) % 8));
          line = Bytes(1, '\0') + nulls;
          for (const FakeCell& c : row)
            if (!c.null) line += c.binary;
        } else {
          for (const FakeCell& c : row) line += c.null ? Bytes("\xFB") : lstr(c.text);
        }
        send(line);
      }
      if (r.error_after_rows) return send_error(r.error_after_rows, "70100", "Query execution was interrupted");
      if (deprecate()) send_ok(FakeResult(ok(0, "", r.warnings)), more, 0xFE);
      else send_eof(r.warnings, more);
    }
  }
};

inline std::shared_ptr<FakeSession> FakeMySql::connect() {
  sessions.push_back(std::make_shared<FakeSession>(*this, uint32_t(40 + sessions.size())));
  return sessions.back();
}
