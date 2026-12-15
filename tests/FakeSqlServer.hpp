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

// A pretend SQL Server for the host tests, written from [MS-TDS]: it takes a client's bytes (feed()), checks their shape, and puts its own in `out`. It does
// PRELOGIN, LOGIN7, batches, sp_executesql, attentions and routing; what it answers to SQL is up to the test (`answer`), which puts the tokens together with
// the functions in `tds`.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace tds {

using Bytes = std::string;

inline Bytes u8(uint32_t v) { return Bytes(1, char(v)); }
inline Bytes u16(uint32_t v) { return u8(v) + u8(v >> 8); }
inline Bytes u32(uint32_t v) { return u16(v) + u16(v >> 16); }
inline Bytes u64(uint64_t v) { return u32(uint32_t(v)) + u32(uint32_t(v >> 32)); }
inline Bytes hex(const char* text) {
  Bytes b;
  for (int high = -1; *text; ++text) {
    if (*text == ' ') continue;
    const int v = *text <= '9' ? *text - '0' : (*text | 32) - 'a' + 10;
    if (high < 0) high = v;
    else b += char(high * 16 + v), high = -1;
  }
  return b;
}
// UTF-8 to UTF-16LE and back.
inline Bytes wide(const std::string& s) {
  Bytes b;
  for (size_t i = 0; i < s.size();) {
    const uint8_t c = uint8_t(s[i]);
    const int extra = c < 0x80 ? 0 : c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
    uint32_t cp = extra == 0 ? c : c & (0x3F >> extra);
    for (int k = 1; k <= extra; ++k) cp = (cp << 6) | (uint8_t(s[i + k]) & 0x3F);
    i += extra + 1;
    if (cp >= 0x10000) b += u16(0xD800 + ((cp - 0x10000) >> 10)) + u16(0xDC00 + ((cp - 0x10000) & 0x3FF));
    else b += u16(cp);
  }
  return b;
}
inline std::string narrow(const Bytes& b) {
  std::string s;
  for (size_t i = 0; i + 1 < b.size(); i += 2) {
    uint32_t cp = uint8_t(b[i]) | uint8_t(b[i + 1]) << 8;
    if (cp >= 0xD800 && cp < 0xDC00 && i + 3 < b.size()) {
      cp = 0x10000 + ((cp - 0xD800) << 10) + ((uint8_t(b[i + 2]) | uint8_t(b[i + 3]) << 8) - 0xDC00);
      i += 2;
    }
    if (cp < 0x80) s += char(cp);
    else if (cp < 0x800) s += char(0xC0 | cp >> 6), s += char(0x80 | (cp & 63));
    else if (cp < 0x10000) s += char(0xE0 | cp >> 12), s += char(0x80 | (cp >> 6 & 63)), s += char(0x80 | (cp & 63));
    else s += char(0xF0 | cp >> 18), s += char(0x80 | (cp >> 12 & 63)), s += char(0x80 | (cp >> 6 & 63)), s += char(0x80 | (cp & 63));
  }
  return s;
}
inline Bytes b_varchar(const std::string& s) { const Bytes w = wide(s); return u8(uint32_t(w.size() / 2)) + w; }
inline Bytes us_varchar(const std::string& s) { const Bytes w = wide(s); return u16(uint32_t(w.size() / 2)) + w; }

// --- Tokens
enum : uint32_t { kMore = 1, kFailed = 2, kCount = 0x10, kAttention = 0x20, kSelect = 0xC1, kInsert = 0xC3, kUpdate = 0xC5 };
inline Bytes done(uint32_t status = 0, uint32_t command = 0, uint64_t count = 0, uint8_t token = 0xFD) { return u8(token) + u16(status) + u16(command) + u64(count); }
inline Bytes env(uint8_t type, const Bytes& values) { return u8(0xE3) + u16(uint32_t(values.size() + 1)) + u8(type) + values; }
inline Bytes env_text(uint8_t type, const std::string& now, const std::string& before) { return env(type, b_varchar(now) + b_varchar(before)); }
inline Bytes message(uint8_t token, uint32_t number, uint8_t severity, const std::string& text, const std::string& procedure = "", uint32_t line = 1, uint8_t state = 1) {
  const Bytes body = u32(number) + u8(state) + u8(severity) + us_varchar(text) + b_varchar("FAKE") + b_varchar(procedure) + u32(line);
  return u8(token) + u16(uint32_t(body.size())) + body;
}
inline Bytes error(uint32_t number, const std::string& text, uint8_t severity = 16, const std::string& procedure = "", uint32_t line = 1) { return message(0xAA, number, severity, text, procedure, line); }
inline Bytes info(uint32_t number, const std::string& text, uint8_t severity = 0) { return message(0xAB, number, severity, text); }
inline Bytes login_ack(uint32_t version = 0x74000004, uint8_t major = 16, uint8_t minor = 0, uint16_t build = 1000) {
  const Bytes body = u8(1) + u8(version >> 24) + u8(version >> 16) + u8(version >> 8) + u8(version) + b_varchar("Microsoft SQL Server") + u8(major) + u8(minor) + u8(build >> 8) + u8(build);
  return u8(0xAD) + u16(uint32_t(body.size())) + body;
}

struct Column {
  Bytes type;        // TYPE_INFO
  std::string name;
  std::string table;   // text, ntext and image only
};
inline const Bytes kLatin1 = hex("0904D00034");
inline Bytes nvarchar_type(uint32_t bytes = 8000) { return u8(0xE7) + u16(bytes) + kLatin1; }
inline Bytes columns(const std::vector<Column>& list) {
  Bytes b = u8(0x81) + u16(uint32_t(list.size()));
  for (const Column& c : list) {
    b += u32(0) + u16(9) + c.type;
    const uint8_t id = uint8_t(c.type[0]);
    if (id == 0x22 || id == 0x23 || id == 0x63) b += u8(2) + us_varchar("dbo") + us_varchar(c.table);
    b += b_varchar(c.name);
  }
  return b;
}
inline Bytes row(const Bytes& values) { return u8(0xD1) + values; }
inline Bytes nvarchar(const std::string& s) { const Bytes w = wide(s); return u16(uint32_t(w.size())) + w; }
// A (max) value in chunks of `chunk` bytes; `known`: with its length in front.
inline Bytes chunks(const Bytes& data, size_t chunk, bool known) {
  Bytes b = u64(known ? data.size() : ~uint64_t{1});
  for (size_t i = 0; i < data.size(); i += chunk) {
    const Bytes part = data.substr(i, chunk);
    b += u32(uint32_t(part.size())) + part;
  }
  return b + u32(0);
}
// A whole answer of nvarchar columns: names, and rows of texts (the text "\1" is NULL).
inline const std::string kNull = "\1";
inline Bytes table(const std::vector<std::string>& names, const std::vector<std::vector<std::string>>& rows, uint32_t status = kCount) {
  std::vector<Column> list;
  for (const std::string& n : names) list.push_back({nvarchar_type(), n, ""});
  Bytes b = columns(list);
  for (const auto& r : rows) {
    b += u8(0xD1);
    for (const std::string& v : r) b += v == kNull ? u16(0xFFFF) : nvarchar(v);
  }
  return b + done(status, kSelect, rows.size());
}

}  // namespace tds

struct FakeSqlServer {
  using Bytes = tds::Bytes;
  struct Parameter {
    std::string name;
    uint8_t type = 0;
    uint32_t size = 0;
    Bytes value;
  };

  // --- How it behaves
  uint8_t encryption = 2;          // the answer about encryption in PRELOGIN
  std::string user = "sa", password = "s3cr\xC3\xA9t";
  uint32_t protocol = 0x74000004;
  uint8_t major = 16;
  int edition = 3;
  std::string route_host;          // sends every login on to there
  uint16_t route_port = 0;
  uint32_t packet_size = 0;        // tells the client to use this size
  size_t answer_packet = 4096;     // the size of its own packets, with their headers
  Bytes login_extra;               // tokens before the LOGINACK
  Bytes login_error;               // answers the login with this instead
  bool silent = false;             // takes everything and says nothing
  bool drop_after_login = false;
  std::function<Bytes(const std::string& sql, const std::vector<Parameter>& parameters)> answer;   // the tokens for a statement
  std::map<std::string, Bytes> answers;   // or here, by the SQL
  // Takes the tokens of a Windows login: true when it goes on (with `reply`); `accepted` says how it ended.
  std::function<bool(const Bytes& token, Bytes* reply, bool* accepted)> windows;
  uint8_t instance_answer = 0xFF;  // the answer about the instance in PRELOGIN (1: it is another one); 0xFF: none
  std::function<void()> on_wait;   // the client waits and there is nothing

  // --- What it saw
  Bytes in, out, stream;           // `stream`: the body of the last message from the client
  uint8_t last_type = 0;
  std::vector<std::string> sql_log;
  std::vector<Parameter> parameters;
  std::string declarations;
  bool interrupted_first = false, interrupted_rows = false;   // an attention gets two messages: how the statement ended (after some rows), and the acknowledgement
  int sspi_messages = 0;
  int logins = 0, attentions = 0, prelogins = 0;
  uint8_t asked_encryption = 0xFF;
  std::string instance;
  uint32_t largest_packet = 0, packets = 0;
  uint64_t transaction = 0, seen_transaction = 0;
  std::map<std::string, std::string> login;   // the texts of LOGIN7
  Bytes login_raw, password_raw;
  uint32_t wanted_version = 0, wanted_packet = 0;
  bool asked_utf8 = false, dropped = false;
  std::vector<std::string> complaints;        // what the client did wrong

  // A new connection: nothing of the one before is left.
  void fresh() {
    in.clear(), out.clear(), stream.clear();
    stream_open = dropped = dropping = false;
    packets = 0;
    transaction = 0;
  }
  void complain(const std::string& what) { complaints.push_back(what); }

  // Cuts tokens into packets.
  Bytes packets_of(const Bytes& body, uint8_t type = 4) const {
    Bytes b;
    size_t at = 0;
    uint8_t number = 1;
    do {
      const size_t n = std::min(body.size() - at, answer_packet - 8);
      const size_t length = n + 8;
      b += tds::u8(type) + tds::u8(at + n == body.size() ? 1 : 0) + tds::u8(uint32_t(length >> 8)) + tds::u8(uint32_t(length)) + tds::u16(0x3300) + tds::u8(number++) + tds::u8(0);
      b += body.substr(at, n);
      at += n;
    } while (at < body.size());
    return b;
  }
  void say(const Bytes& tokens) { out += packets_of(tokens); }

  void feed(const uint8_t* data, size_t size) {
    in.append(reinterpret_cast<const char*>(data), size);
    while (in.size() >= 8) {
      const uint32_t length = uint32_t(uint8_t(in[2])) << 8 | uint8_t(in[3]);
      if (length < 8) return complain("a packet with an impossible length");
      if (in.size() < length) return;
      const uint8_t type = uint8_t(in[0]), status = uint8_t(in[1]);
      if (uint8_t(in[6]) != uint8_t(++packets)) complain("packets are not numbered");
      if (length > largest_packet) largest_packet = length;
      if (!stream_open) stream.clear(), last_type = type;
      if (type != last_type) complain("a message of two types");
      stream_open = !(status & 1);
      stream += in.substr(8, length - 8);
      in.erase(0, length);
      if (stream_open) continue;
      packets = 0;
      take(type);
    }
  }

  void take(uint8_t type) {
    if (type == 0x12) return prelogin();
    if (type == 0x10) return log_in();
    if (type == 0x11) {
      ++sspi_messages;
      if (!in_windows_login) complain("a token of a Windows login out of place");
      return windows_step(stream);
    }
    if (type == 0x06) {
      ++attentions;
      if (!stream.empty()) complain("an attention with a body");
      if (interrupted_first && !silent) say((interrupted_rows ? tds::table({"a"}, {{"1"}, {"2"}}, tds::kMore) : tds::Bytes()) + tds::done(tds::kFailed, 0xFD));
      if (!silent) say(tds::done(tds::kAttention));
      return;
    }
    if (type != 0x01 && type != 0x03) return complain("an unknown message");
    size_t at = 0;
    const uint32_t total = get(&at, 4), header = get(&at, 4), kind = get(&at, 2);
    if (total != 22 || header != 18 || kind != 2) complain("bad ALL_HEADERS");
    seen_transaction = get(&at, 8);
    if (seen_transaction != transaction) complain("the wrong transaction");
    if (get(&at, 4) != 1) complain("bad request count");
    parameters.clear();
    declarations.clear();
    std::string sql;
    if (type == 0x01) {
      sql = tds::narrow(stream.substr(at));
    } else {
      if (get(&at, 2) != 0xFFFF || get(&at, 2) != 10 || get(&at, 2) != 0) complain("not a call of sp_executesql");
      std::vector<Parameter> all;
      while (at < stream.size()) all.push_back(parameter(&at));
      if (all.empty()) return complain("sp_executesql without a statement");
      sql = tds::narrow(all[0].value);
      if (all.size() > 1) declarations = tds::narrow(all[1].value);
      if (all.size() > 2) parameters.assign(all.begin() + 2, all.end());
    }
    sql_log.push_back(sql);
    if (silent) return;
    if (dropping) {
      dropped = true;
      return;
    }
    Bytes tokens;
    const auto known = answers.find(sql);
    if (known != answers.end()) tokens = known->second;
    else if (sql.find("EngineEdition") != std::string::npos) tokens = tds::columns({{tds::hex("38"), "", ""}}) + tds::row(tds::u32(uint32_t(edition))) + tds::done(tds::kCount, tds::kSelect, 1);
    else if (answer) tokens = answer(sql, parameters);
    else tokens = tds::done();
    if (!tokens.empty()) say(tokens);
  }
  bool dropping = false;   // hangs up at the next statement

 private:
  bool stream_open = false;

  uint64_t get(size_t* at, size_t bytes) {
    if (stream.size() - *at < bytes) {
      complain("a message that is too short");
      *at = stream.size();
      return 0;
    }
    uint64_t v = 0;
    for (size_t i = 0; i < bytes; ++i) v |= uint64_t(uint8_t(stream[*at + i])) << (8 * i);
    *at += bytes;
    return v;
  }
  Bytes bytes(size_t* at, size_t count) {
    const Bytes b = stream.substr(*at, count);
    if (b.size() != count) complain("a value that is too short");
    *at += b.size();
    return b;
  }

  Parameter parameter(size_t* at) {
    Parameter p;
    p.name = tds::narrow(bytes(at, 2 * get(at, 1)));
    if (get(at, 1) != 0) complain("parameter flags");
    p.type = uint8_t(get(at, 1));
    switch (p.type) {
      case 0x26: case 0x68: case 0x6D:
        p.size = uint32_t(get(at, 1));
        p.value = bytes(at, get(at, 1));
        break;
      case 0xE7: case 0xA5: {
        p.size = uint32_t(get(at, 2));
        if (p.type == 0xE7 && bytes(at, 5) != collation) complain("not the collation of the database");
        if (p.size != 0xFFFF) {
          p.value = bytes(at, get(at, 2));
          if (p.value.size() > p.size) complain("a value longer than its type");
          break;
        }
        const uint64_t total = get(at, 8);
        while (const size_t n = get(at, 4)) p.value += bytes(at, n);
        if (total != p.value.size()) complain("chunks that do not add up");
        break;
      }
      default: complain("a type of parameter that is not known"); *at = stream.size(); break;
    }
    return p;
  }

  void prelogin() {
    ++prelogins;
    for (size_t at = 0; at < stream.size() && uint8_t(stream[at]) != 0xFF; at += 5) {
      const size_t offset = uint8_t(stream[at + 1]) << 8 | uint8_t(stream[at + 2]), length = uint8_t(stream[at + 3]) << 8 | uint8_t(stream[at + 4]);
      if (offset + length > stream.size()) return complain("a PRELOGIN option outside of the message");
      if (stream[at] == 1) asked_encryption = uint8_t(stream[offset]);
      if (stream[at] == 2) instance = stream.c_str() + offset;
    }
    if (silent) return;
    if (instance_answer != 0xFF) {
      out += packets_of(tds::hex("00 0010 0006 01 0016 0001 02 0017 0001 FF") + tds::hex("100003E80000") + tds::u8(encryption) + tds::u8(instance_answer));
      return;
    }
    // VERSION and ENCRYPTION
    out += packets_of(tds::hex("00 000B 0006 01 0011 0001 FF") + tds::hex("100003E80000") + tds::u8(encryption));
  }

  std::string login_text(size_t entry) {
    size_t at = entry;
    const size_t offset = get(&at, 2), length = get(&at, 2);
    if (offset + 2 * length > stream.size()) {
      complain("a LOGIN7 text outside of the message");
      return "";
    }
    return tds::narrow(stream.substr(offset, 2 * length));
  }
  void log_in() {
    ++logins;
    login_raw = stream;
    size_t at = 0;
    if (get(&at, 4) != stream.size()) complain("LOGIN7 does not know its length");
    wanted_version = uint32_t(get(&at, 4));
    wanted_packet = uint32_t(get(&at, 4));
    static const char* const names[] = {"host", "user", "password", "program", "server", "", "library", "language", "database"};
    for (size_t i = 0; i < 9; ++i)
      if (i != 5) login[names[i]] = login_text(36 + 4 * i);
    size_t entry = 44;
    const size_t offset = get(&entry, 2), length = get(&entry, 2);
    password_raw = stream.substr(offset, 2 * length);
    Bytes clear = password_raw;
    for (char& c : clear) {
      const uint8_t b = uint8_t(c) ^ 0xA5;
      c = char(b << 4 | b >> 4);
    }
    login["password"] = tds::narrow(clear);
    if (uint8_t(stream[27]) & 0x10) {
      entry = 56;
      size_t where = get(&entry, 2);
      if (get(&entry, 2) != 4) complain("the extension of LOGIN7");
      size_t extension = get(&where, 4);
      while (extension < stream.size() && uint8_t(stream[extension]) != 0xFF) {
        const uint8_t feature = uint8_t(get(&extension, 1));
        extension += get(&extension, 4);
        if (feature == 0x0A) asked_utf8 = true;
      }
      if (extension + 1 != stream.size()) complain("the end of the extensions");
    }
    if (silent) return;
    if (!login_error.empty()) return say(login_error);
    if (!route_host.empty()) {
      const Bytes route = tds::u8(0) + tds::u16(route_port) + tds::us_varchar(route_host);
      return say(tds::login_ack(protocol, major) + tds::env(20, tds::u16(uint32_t(route.size())) + route + tds::u16(0)) + tds::done());
    }
    if (uint8_t(stream[25]) & 0x80) {
      entry = 78;
      const size_t offset = get(&entry, 2);
      size_t length = get(&entry, 2);
      entry = 90;
      const size_t large = get(&entry, 4);
      if (length == 0xFFFF && large) length = large;
      if (!login["user"].empty() || !login["password"].empty()) complain("a Windows login with a user or password in the open");
      if (!windows || offset + length > stream.size()) return complain("a Windows login that cannot be");
      in_windows_login = true;
      return windows_step(stream.substr(offset, length));
    }
    if (login["user"] != user || login["password"] != password) return say(tds::error(18456, "Login failed for user '" + login["user"] + "'.", 14) + tds::done(tds::kFailed));
    welcome(Bytes());
  }
  bool in_windows_login = false;
  void windows_step(const Bytes& token) {
    Bytes reply;
    bool accepted = false;
    const bool more = windows(token, &reply, &accepted);
    const Bytes said = reply.empty() ? Bytes() : tds::hex("ED") + tds::u16(uint32_t(reply.size())) + reply;
    if (more) return say(said);
    in_windows_login = false;
    if (!accepted) return say(tds::error(18452, "Login failed. The login is from an untrusted domain and cannot be used with Integrated authentication.", 14) + tds::done(tds::kFailed));
    welcome(said);
  }
  void welcome(const Bytes& last_token) {
    const std::string database = login["database"].empty() ? "master" : login["database"];
    Bytes b = last_token + tds::env_text(1, database, "master") + tds::info(5701, "Changed database context to '" + database + "'.") + tds::env(7, tds::u8(5) + collation + tds::u8(0)) +
              tds::env_text(2, "us_english", "") + tds::info(5703, "Changed language setting to us_english.") + login_extra + tds::login_ack(protocol, major);
    if (packet_size) b += tds::env_text(4, std::to_string(packet_size), "4096");
    if (asked_utf8) b += tds::hex("AE 0A 01000000 01 FF");
    say(b + tds::done());
    if (drop_after_login) dropping = true;
  }

 public:
  Bytes collation = tds::hex("0904D00034");
};
