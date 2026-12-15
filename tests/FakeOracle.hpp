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

// A pretend Oracle server for the host tests: the listener, the login with both kinds of verifier (it takes the password out of what the client sends, and compares it), statements
// with their parameters, rows, cursors, large objects, markers and transactions. It takes a client's bytes (feed()), checks their shape to the last byte, and puts its own in
// `out`. What it answers to SQL is up to the test (`answer`), which puts messages together with the functions in `ora`. It shares no code with the driver but the ciphers.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "Crypto/Crypto.hpp"
#include "Crypto/Kdf.hpp"

namespace ora {

using Bytes = std::string;

inline Bytes u8(uint32_t v) { return Bytes(1, char(v)); }
inline Bytes be16(uint32_t v) { return u8(v >> 8) + u8(v); }
inline Bytes be32(uint32_t v) { return be16(v >> 16) + be16(v); }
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
inline std::string to_hex(const Bytes& b) {
  std::string s;
  char two[3];
  for (char c : b) snprintf(two, sizeof two, "%02X", uint8_t(c)), s += two;
  return s;
}
// A number in as few bytes as it needs.
inline Bytes ub(uint64_t v) {
  Bytes b;
  for (; v; v >>= 8) b.insert(b.begin(), char(v));
  return u8(uint32_t(b.size())) + b;
}
inline Bytes sb(int64_t v) {
  Bytes b = ub(v < 0 ? uint64_t(0) - uint64_t(v) : uint64_t(v));
  if (v < 0) b[0] = char(b[0] | 0x80);
  return b;
}
// Bytes with their length, in chunks of `chunk` when they are long (or always, when `chunked`).
inline Bytes clr(const Bytes& v, size_t chunk = 64, bool chunked = false) {
  if (v.size() < 253 && !chunked) return u8(uint32_t(v.size())) + v;
  Bytes b = u8(254);
  for (size_t i = 0; i < v.size(); i += chunk) b += ub(std::min(chunk, v.size() - i)) + v.substr(i, chunk);
  return b + ub(0);
}
inline Bytes counted(const Bytes& v) { return v.empty() ? ub(0) : ub(v.size()) + clr(v); }
// UTF-8 to UTF-16BE (of the first three planes' worth that tests use: no more than two units for a character) and back.
inline Bytes wide(const std::string& s) {
  Bytes b;
  for (size_t i = 0; i < s.size();) {
    const uint8_t c = uint8_t(s[i]);
    const int extra = c < 0x80 ? 0 : c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
    uint32_t cp = extra == 0 ? c : c & (0x3F >> extra);
    for (int k = 1; k <= extra; ++k) cp = (cp << 6) | (uint8_t(s[i + k]) & 0x3F);
    i += extra + 1;
    if (cp >= 0x10000) b += be16(0xD800 + ((cp - 0x10000) >> 10)) + be16(0xDC00 + ((cp - 0x10000) & 0x3FF));
    else b += be16(cp);
  }
  return b;
}

// --- Types
enum : uint8_t { kVarchar = 1, kNumber = 2, kLong = 8, kRowid = 11, kDate = 12, kRaw = 23, kLongRaw = 24, kChar = 96, kFloat = 100, kDouble = 101, kCursor = 102, kObject = 109, kClob = 112, kBlob = 113,
                 kBfile = 114, kJson = 119, kVector = 127, kTimestamp = 180, kTimestampTz = 181, kIntervalYm = 182, kIntervalDs = 183, kUrowid = 208, kTimestampLtz = 231, kBoolean = 252 };

struct Column {
  std::string name;
  uint8_t type = kVarchar;
  uint32_t size = 100;
  int precision = 0, scale = 0;
  uint8_t form = 1;
  std::string schema, type_name;
};

// --- Messages. `fv` is the field version.
inline Bytes describe_body(const std::vector<Column>& columns, int fv) {
  Bytes b = ub(1000) + ub(columns.size());
  if (!columns.empty()) b += u8(1);
  uint32_t place = 0;
  for (const Column& c : columns) {
    b += u8(c.type) + u8(0) + u8(uint32_t(c.precision)) + u8(uint32_t(c.scale)) + ub(c.size) + ub(0) + ub(0) + counted(c.type_name.empty() ? "" : Bytes(16, 'o')) + ub(1);
    b += ub(c.form == 2 ? 2000 : 873) + u8(c.form) + ub(c.size);
    if (fv >= 8) b += ub(0);
    b += u8(1) + u8(0) + counted(c.name) + counted(c.schema) + counted(c.type_name) + ub(++place) + ub(0);
    if (fv >= 17) b += counted("") + counted("DOM");
    if (fv >= 20) b += place == 1 ? ub(1) + u8(1) + ub(1) + u8(1) + counted("Display") + counted("yes") + ub(0) + ub(0) : ub(0);
    if (fv >= 24) b += ub(3) + u8(2) + u8(0);
  }
  return b + counted(hex("787C0C1B0F1E32")) + ub(0) + ub(1) + ub(2) + ub(3) + counted("");
}
inline Bytes describe(const std::vector<Column>& columns, int fv) { return u8(16) + clr("what") + describe_body(columns, fv); }
inline Bytes row_header(const Bytes& bits = "") { return u8(6) + u8(2) + ub(1) + ub(1) + ub(2) + ub(0) + ub(bits.size()) + (bits.empty() ? "" : u8(uint32_t(bits.size())) + bits) + counted(""); }
inline Bytes row(const Bytes& values) { return u8(7) + values; }
inline Bytes bit_vector(uint32_t sent, const Bytes& bits) { return u8(21) + ub(sent) + bits; }

struct End {
  uint32_t error = 0;
  std::string text;
  uint64_t rows = 0;
  uint32_t cursor = 0;
  int position = 0;
  uint8_t warning = 0;
  bool open = false;    // a transaction
  bool details = false; // errors of single rows, as after executing many at once
};
inline Bytes end(const End& e, int fv) {
  Bytes b = u8(4) + ub(e.open ? 3 : 1) + ub(7) + ub(uint32_t(e.rows)) + ub(e.error & 0xFFFF) + ub(0) + ub(0) + ub(e.cursor) + sb(e.position);
  b += u8(3) + u8(0) + u8(0) + u8(0) + u8(0) + u8(e.warning) + ub(73196) + ub(4) + u8(0) + ub(151) + ub(2) + ub(0) + u8(0) + u8(0) + ub(0) + ub(0) + counted("");
  if (e.details) {
    b += ub(2) + u8(3) + ub(1) + ub(1722);
    b += ub(2) + u8(254) + ub(2) + ub(1) + ub(2) + ub(2) + u8(0);
    b += ub(1) + u8(1) + ub(5) + clr("ORA-1") + u8(0) + u8(0);
  } else {
    b += ub(0) + ub(0) + ub(0);
  }
  b += ub(e.error) + ub(e.rows);
  if (fv >= 14) b += ub(3) + ub(0);
  if (e.error) b += clr(e.text);
  return b;
}
inline Bytes warning(uint32_t number, const std::string& text) { return u8(15) + ub(number) + ub(text.size()) + ub(0) + clr(text); }

// --- Values
inline Bytes rowid(uint32_t object, uint32_t file, uint32_t block, uint32_t slot) { return u8(13) + ub(object) + ub(file) + u8(0) + ub(block) + ub(slot); }
inline Bytes lob_value(const Bytes& locator, uint64_t size) { return ub(locator.size()) + ub(size) + ub(8060) + clr(locator); }
inline Bytes bfile_value(const Bytes& locator) { return ub(locator.size()) + clr(locator); }
inline Bytes inline_value(const Bytes& data, const Bytes& locator) { return ub(locator.size()) + ub(data.size()) + ub(0) + clr(data) + clr(locator); }
inline Bytes object_value(const Bytes& packed) { return counted("toid") + counted("oid") + counted("") + ub(1) + ub(packed.size()) + ub(0) + (packed.empty() ? "" : clr(packed)); }
inline Bytes long_value(const Bytes& data) { return clr(data, 1000, true) + sb(0) + ub(0); }

// What a client asks for.
struct Bind {
  uint8_t type = 0, form = 0;
  uint32_t size = 0;
  uint64_t flags = 0;
  uint32_t prefetch = 0;
  bool given = false, null = true;
  Bytes value;
};
struct Call {
  std::string sql;
  uint32_t options = 0, cursor = 0, iterations = 0;
  bool query = false;
  std::vector<Bind> binds, defines;
};

}  // namespace ora

struct FakeOracle {
  using Bytes = ora::Bytes;

  // --- What kind of server it is
  std::string user = "SCOTT", password = "tiger";
  uint32_t mode = 0;                  // the rights the user may have
  int verifier = 12;                  // 12, 11, or 10 for one that is too old
  bool old_flag = false;              // the other number of the 11g verifier
  uint16_t version = 319;
  bool fast = true, marks_end = true;
  bool end_message = false;           // marks the end with a message instead of with a flag of the packet
  int fv = 24;                        // the field version
  uint32_t sdu = 8192;
  uint16_t charset = 873, national = 2000;
  bool long_strings = false, needs_encryption = false;
  uint32_t release = 0x17060000;      // 23.6.0.0.0
  std::string refusal, redirect;      // the text of the answer to CONNECT
  bool redirect_apart = true;
  int resends = 0;
  uint8_t resend_flags = 0;
  uint32_t login_error = 0;
  std::string login_text;
  bool lies = false;                  // does not know the password, and cannot show that it does
  uint32_t rounds = 64;               // (4096 in real ones)
  bool close_after_login = false;

  // --- What it answers
  std::function<Bytes(const ora::Call&)> answer;           // to a statement: whole messages
  std::function<Bytes(uint32_t cursor, uint32_t rows)> fetch;
  std::map<std::string, Bytes> sessions;                   // answers to the driver's own statements, by how they begin
  std::vector<std::string> output;                         // of DBMS_OUTPUT
  bool hang = false;                                       // says nothing until it is asked to stop
  bool break_off = false;                                  // what it answers is cut off by a marker, and `after_break` follows
  Bytes after_break;
  bool ignore_interrupts = false;
  int extra_resets = 0;
  Bytes before_packets;                                    // raw packets in front of the next answer
  size_t packet_limit = 8000;                              // how much goes into a packet
  bool answers_calls = true;
  struct Lob {
    Bytes data;          // as it is sent
    bool text = false, wide = false, open = false, temporary = false, file = false;
  };
  std::map<int, Lob> lobs;

  // --- What happened
  Bytes out;
  bool dropped = false;
  std::function<void()> on_wait;
  std::vector<std::string> complaints, log;
  std::string connect_string;
  uint8_t connect_flags = 0;
  std::map<std::string, std::string> login;
  std::string login_user;
  uint32_t login_mode = 0;
  bool in_transaction = false;
  int closed_cursors = 0, freed = 0, markers_seen = 0;
  bool logged_off = false;
  ora::Call last;
  size_t largest_packet = 0;

  void fresh() {
    out.clear(), in_.clear(), message_.clear();
    long_lengths_ = apart_ = false;
    dropped = false;
    sequence_ = 0;
    waiting_ = Waiting::Nothing;
    late_ = false;
  }

  void feed(const void* data, size_t size) {
    in_.append(static_cast<const char*>(data), size);
    while (in_.size() >= 8 && !dropped) {
      const size_t length = long_lengths_ ? num(in_, 0, 4) : num(in_, 0, 2);
      if (!long_lengths_ && (in_[2] || in_[3])) complain("a checksum nobody asked for");
      if (length < 8 || length > 1 << 21) return complain("the length of a packet"), drop();
      if (in_.size() < length) return;
      largest_packet = std::max(largest_packet, length);
      const uint8_t type = uint8_t(in_[4]), flags = uint8_t(in_[5]);
      const Bytes body = in_.substr(8, length - 8);
      in_.erase(0, length);
      packet(type, flags, body, length);
    }
  }

  // Raw packets and whole answers, for tests that say themselves what comes.
  Bytes packet_of(uint8_t type, const Bytes& body, uint8_t flags = 0) const {
    const uint32_t n = uint32_t(body.size() + 8);
    return (long_lengths_ ? ora::be32(n) : ora::be16(n) + ora::be16(0)) + ora::u8(type) + ora::u8(flags) + ora::be16(0) + body;
  }
  void send(Bytes message, bool finished = true) {
    out += before_packets;
    before_packets.clear();
    const bool flag = finished && marks_end && logged_in_ && !end_message;
    if (finished && marks_end && logged_in_ && end_message) message += ora::u8(29);
    size_t at = 0;
    do {
      const Bytes part = message.substr(at, packet_limit);
      at += part.size();
      out += packet_of(6, ora::be16(flag && at == message.size() ? 0x2000 : 0) + part);
    } while (at < message.size());
  }
  Bytes marker(uint8_t what) const { return packet_of(12, ora::u8(1) + ora::u8(0) + ora::u8(what)); }
  Bytes end(uint32_t error = 0, const std::string& text = "", uint64_t rows = 0, uint32_t cursor = 0) const {
    ora::End e;
    e.error = error, e.text = text, e.rows = rows, e.cursor = cursor, e.open = in_transaction;
    return ora::end(e, fv);
  }
  Bytes locator(int id) const {
    Bytes l(40, '\0');
    const auto found = lobs.find(id);
    if (found != lobs.end() && found->second.temporary) l[4] = 0x40;
    if (found != lobs.end() && found->second.wide) l[6] = char(0x80);
    l[10] = char(id >> 8), l[11] = char(id);
    l[20] = 'L';
    return l;
  }
  bool did(const std::string& what) const {
    for (const std::string& l : log)
      if (l == what) return true;
    return false;
  }

 private:
  enum class Waiting { Nothing, Stop, Reset };

  struct Reader {
    const Bytes& b;
    size_t at = 0;
    bool bad = false;
    uint8_t u8() {
      if (at >= b.size()) return bad = true, 0;
      return uint8_t(b[at++]);
    }
    uint64_t be(int n) {
      uint64_t v = 0;
      while (n-- > 0) v = v << 8 | u8();
      return v;
    }
    uint64_t ub() {
      const int n = u8();
      if (n > 8) return bad = true, 0;
      return be(n);
    }
    Bytes raw(size_t n) {
      if (n > b.size() - at) return bad = true, Bytes();
      at += n;
      return b.substr(at - n, n);
    }
    Bytes clr(bool* null = nullptr) {
      const uint8_t n = u8();
      if (null) *null = n == 0 || n == 255;
      if (n == 0 || n == 255) return Bytes();
      if (n != 254) {
        if (n == 253) bad = true;
        return raw(n);
      }
      Bytes v;
      for (;;) {
        const uint64_t part = ub();
        if (part == 0 || bad) return v;
        v += raw(size_t(part));
      }
    }
    Bytes counted() { return ub() ? clr() : Bytes(); }
    void zeros(int n) {
      while (n-- > 0)
        if (u8() != 0) bad = true;
    }
    void is(uint64_t v) {
      if (ub() != v) bad = true;
    }
    void byte(uint8_t v) {
      if (u8() != v) bad = true;
    }
    bool done() const { return at == b.size(); }
  };

  static size_t num(const Bytes& b, size_t at, int n) {
    size_t v = 0;
    while (n-- > 0) v = v << 8 | uint8_t(b[at++]);
    return v;
  }
  void complain(const std::string& what) { complaints.push_back(what); }
  void drop() { dropped = true; }

  void packet(uint8_t type, uint8_t flags, const Bytes& body, size_t length) {
    if (type == 1) return connect(flags, body);
    if (type == 12) return marked(body);
    if (type != 6) return complain("a packet of type " + std::to_string(type));
    if (body.size() < 2) return complain("a data packet without flags");
    const size_t data_flags = num(body, 0, 2);
    if (data_flags == 0x40) {
      if (body.size() != 2 || !logged_off) complain("the end comes without a logoff");
      log.push_back("END");
      return drop();
    }
    if (data_flags) complain("flags of a data packet");
    if (apart_) {
      apart_ = false;
      connect_string = body.substr(2);
      return greet();
    }
    if (length > sdu) complain("a packet is longer than was agreed on");
    message_ += body.substr(2);
    if (length == sdu) return;   // (more is to come)
    const Bytes m = std::move(message_);
    message_.clear();
    if (waiting_ != Waiting::Nothing) complain("a message in the middle of an answer");
    message(m);
  }

  // --- The listener
  void connect(uint8_t flags, const Bytes& body) {
    connect_flags = flags;
    Reader r{body};
    if (r.be(2) != 319 || r.be(2) != 300 || r.be(2) != 1 || r.be(2) != 8192 || r.be(2) != 8192 || r.be(2) != 0x4F98 || r.be(2) != 0 || r.be(2) != 1) complain("the front of CONNECT");
    const size_t length = size_t(r.be(2)), offset = size_t(r.be(2));
    if (offset != 74 || r.be(4) != 0 || r.be(2) != 0x8484) complain("where the connect string is");
    r.zeros(24);
    if (r.be(4) != 8192 || r.be(4) != 8192) complain("the sizes in CONNECT");
    r.zeros(8);
    if (r.bad || r.at != 66) complain("CONNECT is cut short");
    if (length > 230) {
      apart_ = true;
      if (!r.done()) complain("the connect string comes twice");
      return;
    }
    connect_string = r.raw(length);
    if (!r.done() || r.bad) complain("the length of the connect string");
    greet();
  }
  void greet() {
    if (resends > 0) {
      --resends;
      out += packet_of(11, "", resend_flags);
      return;
    }
    if (!refusal.empty()) {
      out += packet_of(4, ora::u8(34) + ora::u8(0) + ora::be16(uint32_t(refusal.size())) + refusal);
      return drop();
    }
    if (!redirect.empty()) {
      const Bytes length = ora::be16(uint32_t(redirect.size()));
      if (redirect_apart) out += packet_of(5, length) + packet_of(6, ora::be16(0) + redirect.substr(0, 20)) + packet_of(6, ora::be16(0) + redirect.substr(20));
      else out += packet_of(5, length + redirect);
      return drop();
    }
    Bytes b = ora::be16(version) + ora::be16(0) + Bytes(10, 'x') + ora::u8(needs_encryption ? 0x10 : 0x04) + Bytes(9, 'y') + ora::be32(sdu);
    if (version >= 318) b += Bytes(5, 'z') + ora::be32((fast ? 0x10000000 : 0) | (marks_end ? 0x02000000 : 0));
    out += packet_of(2, b);
    long_lengths_ = true;
    logged_in_ = false;
  }

  // --- Messages
  void message(const Bytes& m) {
    Reader r{m};
    switch (r.u8()) {
      case 1: {
        check_protocol(r);
        if (!r.done()) complain("behind the protocol message");
        return send(protocol());
      }
      case 2: {
        check_types(r, fv);
        if (!r.done()) complain("behind the data types");
        logged_in_ = true;   // (from here on ends are marked)
        const Bytes answer = types();
        logged_in_ = false;
        send(answer);
        logged_in_ = true;
        return;
      }
      case 34: {
        if (!fast) complain("a fast login that was not offered");
        r.byte(1), r.byte(1), r.byte(0), r.byte(1);
        check_protocol(r);
        r.zeros(5);
        r.byte(13), r.byte(2);
        check_types(r, 24);
        r.byte(3);
        early_ = true;   // (the client does not know the version of the server yet, and writes as for 19c)
        const Bytes challenge = start_login(r);
        logged_in_ = true;
        return send(protocol() + types() + challenge);
      }
      case 19:
        if (!r.done()) complain("behind 'go on'");
        log.push_back("GO ON");
        return send(after_flush_);
      case 17: piggyback(r); break;
      case 3: function(r); break;
      default: complain("a message of type " + std::to_string(uint8_t(m[0])));
    }
    if (r.bad) complain("a message ends in the middle, or has a wrong number in it");
    else if (!r.done()) complain("there is something behind a message: " + ora::to_hex(m.substr(r.at, 40)));
  }
  void check_protocol(Reader& r) {
    r.byte(6), r.byte(0);
    std::string name;
    while (const uint8_t c = r.u8()) name += char(c);
    if (name != "TheoryCraftOS") complain("the name of the driver");
  }
  void check_types(Reader& r, int wanted_fv) {
    if (r.be(2) != 0x6903 || r.be(2) != 0x6903 || r.u8() != 3) complain("the character set");
    const Bytes caps = r.clr(), runtime = r.clr();
    if (caps.size() != 55 || runtime.size() != 13 || caps[0] != 6 || caps[7] != wanted_fv || caps[27] != 1 || runtime[0] != 2 || !(runtime[6] & 4)) complain("what the client can do");
    if (((caps[40] & 0x20) != 0) != (marks_end && version >= 319)) complain("the marks at the end of answers");
    int count = 0;
    std::map<int, int> seen;
    while (const uint64_t type = r.be(2)) {
      const uint64_t as = r.be(2), form = r.be(2);
      if (as == 0 || (form != 1 && form != 10) || r.be(2) != 0 || seen.count(int(type))) return complain("the data types");
      seen[int(type)] = int(as * 100 + form);
      ++count;
    }
    if (count != kTypeCount || seen[2] != 210 || seen[12] != 1210 || seen[1] != 101 || seen[68] != 210 || seen[97] != 9601 || seen[119] != 11901 || seen[127] != 12701 || seen[252] != 25201 || seen[670] != 67001)
      complain("the data types: " + std::to_string(count));
  }
  static constexpr int kTypeCount = 322;
  Bytes protocol() const {
    Bytes caps(50, '\0');
    caps[7] = char(fv);
    Bytes runtime(8, '\0');
    runtime[6] = long_strings ? 4 : 0;
    Bytes fdo = Bytes(5, 'f') + ora::u8(2) + ora::u8(3) + Bytes(5, 'g') + Bytes(2, 'h') + ora::be16(national) + "rest";   // (at 6 + 2 + 3, and three bytes on)
    fdo[0] = 1;
    return ora::u8(1) + ora::u8(6) + ora::u8(0) + "x86_64/Linux 2.4.xx" + ora::u8(0) + ora::u8(charset & 0xFF) + ora::u8(charset >> 8) + ora::u8(1) + ora::u8(2) + ora::u8(0) + Bytes(10, 'e') +
           ora::be16(uint32_t(fdo.size())) + fdo + ora::clr(caps) + ora::clr(runtime);
  }
  Bytes types() const { return ora::u8(2) + ora::be16(1) + ora::be16(1) + ora::be16(1) + ora::be16(0) + ora::be16(40) + ora::be16(0) + ora::be16(2) + ora::be16(2) + ora::be16(10) + ora::be16(0) + ora::be16(0); }

  void header(Reader& r) {
    const uint8_t next = r.u8();
    sequence_ = sequence_ == 255 ? 1 : uint8_t(sequence_ + 1);
    if (next != sequence_) complain("calls are numbered wrongly"), sequence_ = next;
    if (!early_ && fv >= 18) r.is(0);
    early_ = false;
  }
  void piggyback(Reader& r) {
    const uint8_t code = r.u8();
    header(r);
    if (code == 105) {
      r.byte(1);
      for (uint64_t n = r.ub(); n && !r.bad; --n) log.push_back("CLOSE " + std::to_string(r.ub())), ++closed_cursors;
    } else if (code == 96) {
      r.byte(1);
      const uint64_t size = r.ub();
      r.byte(0), r.is(0), r.is(0), r.is(0), r.zeros(3), r.is(0x80111), r.byte(0), r.is(0), r.is(0), r.is(0), r.byte(0), r.byte(0), r.is(0), r.is(0), r.is(0);
      const Bytes all = r.raw(size_t(size));
      for (size_t i = 0; i + 40 <= all.size(); i += 40) {
        const int id = int(num(all, i + 10, 2));
        if (!lobs.count(id) || !lobs[id].temporary) complain("frees what is not a temporary object");
        lobs.erase(id);
        ++freed;
      }
    } else {
      complain("a piggyback of kind " + std::to_string(code));
      r.bad = true;
    }
    const uint8_t next = r.u8();
    if (next == 17) piggyback(r);
    else if (next == 3) function(r);
    else r.bad = true;
  }
  void function(Reader& r) {
    if (late_) {   // it was asked to stop after it had answered: that now hits whatever comes
      late_ = false;
      r.u8();
      header(r);
      r.at = r.b.size();
      out += marker(1);
      pending_ = end(1013, "ORA-01013: user requested cancel of current operation\n");
      waiting_ = Waiting::Reset;
      return;
    }
    const size_t before = r.at;
    const uint8_t code = r.u8();
    if (code == 118 || code == 115) {
      r.at = before;
      Bytes answer = code == 118 ? start_login(r) : finish_login(r);
      send(answer);
      if (close_after_login) drop();
      return;
    }
    header(r);
    switch (code) {
      case 94: return execute(r);
      case 5: {
        const uint32_t cursor = uint32_t(r.ub()), rows = uint32_t(r.ub());
        log.push_back("FETCH " + std::to_string(cursor) + " " + std::to_string(rows));
        return reply(fetch ? fetch(cursor, rows) : end(1001, "ORA-01001: invalid cursor\n"));
      }
      case 14: case 15:
        log.push_back(code == 14 ? "COMMIT" : "ROLLBACK");
        in_transaction = false;
        return reply(call_end(code == 14 ? commit_error : 0));
      case 147: log.push_back("PING"); return reply(ora::u8(9) + ora::ub(in_transaction ? 2 : 0) + ora::ub(5));
      case 9: log.push_back("LOGOFF"), logged_off = true; return reply(ora::u8(9) + ora::ub(0) + ora::ub(5));
      case 96: return lob(r);
      default: complain("a call of kind " + std::to_string(code)), r.bad = true;
    }
  }
 public:
  uint32_t commit_error = 0;
  Bytes flush_rest(const Bytes& rest) {   // asks the client to say "go on", then goes on with `rest`
    after_flush_ = rest;
    flushed_ = true;
    return ora::u8(19);
  }
 private:
  Bytes call_end(uint32_t error) const { return end(error, error ? "ORA-0" + std::to_string(error) + ": it did not work\n" : ""); }

  void reply(const Bytes& message) {
    if (!answers_calls) return;
    if (hang) {
      waiting_ = Waiting::Stop;
      return;
    }
    if (break_off) {
      break_off = false;
      send(message, false);
      out += marker(1);
      pending_ = after_break;
      waiting_ = Waiting::Reset;
      return;
    }
    const bool more = flushed_;
    flushed_ = false;
    send(message, !more);
  }
  void marked(const Bytes& body) {
    ++markers_seen;
    if (body.size() != 3 || body[0] != 1 || body[1] != 0) return complain("the shape of a marker");
    if (body[2] == 3) {
      if (ignore_interrupts) return;
      if (waiting_ == Waiting::Stop) {
        hang = false;
        out += marker(1);
        pending_ = end(1013, "ORA-01013: user requested cancel of current operation\n");
        waiting_ = Waiting::Reset;
      } else if (waiting_ == Waiting::Nothing) {
        late_ = true;
      }
      return;
    }
    if (body[2] != 2) return complain("a marker that says nothing");
    if (waiting_ != Waiting::Reset) return complain("a reset without a reason");
    waiting_ = Waiting::Nothing;
    for (int i = 0; i <= extra_resets; ++i) out += marker(2);
    send(pending_);
  }

  // --- The login
  static Bytes cipher(const Bytes& key, Bytes data, bool decrypt) {
    crypto::Aes aes;
    uint8_t zeros[16] = {};
    if (!aes.set_key(view(key))) return "";
    aes.cbc(zeros, ByteView(reinterpret_cast<uint8_t*>(data.data()), data.size()), decrypt);
    return data;
  }
  static ConstByteView view(const Bytes& b) { return ConstByteView(reinterpret_cast<const uint8_t*>(b.data()), b.size()); }
  static Bytes hashed(crypto::HashKind kind, const Bytes& data, size_t size) {
    uint8_t digest[64];
    crypto::hash(kind, view(data), digest);
    return Bytes(reinterpret_cast<char*>(digest), size);
  }
  static Bytes derived(const Bytes& secret, const Bytes& salt, uint32_t rounds, size_t size) {
    Bytes key(size, '\0');
    (void)crypto::pbkdf2(crypto::HashKind::Sha512, view(secret), view(salt), rounds, ByteView(reinterpret_cast<uint8_t*>(key.data()), key.size()));
    return key;
  }
  static Bytes pair(const std::string& key, const std::string& value, uint32_t flags = 0) { return ora::counted(key) + ora::counted(value) + ora::ub(flags); }
  // The list of names and values in both login messages.
  std::map<std::string, std::string> pairs(Reader& r) {
    std::map<std::string, std::string> all;
    const uint8_t code = r.u8();
    header(r);
    r.byte(1);
    const uint64_t length = r.ub();
    login_mode = uint32_t(r.ub());
    r.byte(1);
    uint64_t count = r.ub();
    r.byte(1), r.byte(1);
    login_user = r.clr();
    if (login_user.size() != length) complain("the length of the user's name");
    if (((login_mode & 0x100) != 0) != (code == 115)) complain("the mode of the login");
    for (; count && !r.bad; --count) {
      const std::string key = r.counted(), value = r.counted();
      all[key] = value;
      const uint64_t flags = r.ub();
      if (flags != (key == "AUTH_SESSKEY" || key == "AUTH_ALTER_SESSION")) complain("the flags of " + key);
    }
    for (const auto& [key, value] : all) login[key] = value;
    if (!r.done() || r.bad) complain("the shape of a login message");
    return all;
  }
  Bytes start_login(Reader& r) {
    const auto said = pairs(r);
    for (const char* key : {"AUTH_TERMINAL", "AUTH_PROGRAM_NM", "AUTH_MACHINE", "AUTH_PID", "AUTH_SID"})
      if (!said.count(key)) complain(std::string(key) + " is missing");
    if (login_error && login_text.empty()) return end(login_error, "ORA-" + std::to_string(login_error) + ": no\n");
    const Bytes salt = verifier == 12 ? Bytes("0123456789abcdef") : Bytes("0123456789");
    if (verifier == 12) {
      stretched_ = derived(password, salt + "AUTH_PBKDF2_SPEEDY_KEY", rounds, 64);
      stored_ = hashed(crypto::HashKind::Sha512, stretched_ + salt, 32);
      mine_ = Bytes("the server's half of the key, 32").substr(0, 32);
    } else {
      stored_ = hashed(crypto::HashKind::Sha1, password + salt, 20) + Bytes(4, '\0');
      mine_ = Bytes("the server's half of the session key, 48 of them").substr(0, 48);
    }
    const uint32_t kind = verifier == 12 ? 0x4815 : verifier == 11 ? (old_flag ? 0xB152 : 0x1B25) : 0x939;
    Bytes b = ora::u8(8) + ora::ub(verifier == 12 ? 5 : 2) + pair("AUTH_SESSKEY", ora::to_hex(cipher(stored_, mine_, false))) + pair("AUTH_VFR_DATA", ora::to_hex(salt), kind);
    if (verifier == 12) b += pair("AUTH_PBKDF2_CSK_SALT", ora::to_hex("fedcba9876543210")) + pair("AUTH_PBKDF2_VGEN_COUNT", std::to_string(rounds)) + pair("AUTH_PBKDF2_SDER_COUNT", "3");
    return b + end();
  }
  Bytes finish_login(Reader& r) {
    auto said = pairs(r);
    const Bytes theirs = cipher(stored_, ora::hex(said["AUTH_SESSKEY"].c_str()), true);
    Bytes key;
    if (verifier == 12) {
      if (theirs.size() != 32) complain("the client's half of the key");
      key = derived(ora::to_hex(theirs.substr(0, 32) + mine_), "fedcba9876543210", 3, 32);
    } else {
      if (theirs.size() != 48) complain("the client's half of the key");
      Bytes mixed(24, '\0');
      for (size_t i = 0; i < 24 && theirs.size() == 48; ++i) mixed[i] = char(theirs[16 + i] ^ mine_[16 + i]);
      key = (hashed(crypto::HashKind::Md5, mixed.substr(0, 16), 16) + hashed(crypto::HashKind::Md5, mixed.substr(16), 16)).substr(0, 24);
    }
    Bytes secret = cipher(key, ora::hex(said["AUTH_PASSWORD"].c_str()), true);
    const size_t padding = secret.empty() ? 0 : uint8_t(secret.back());
    const bool padded = padding >= 1 && padding <= 16 && secret.size() >= 16 + padding && secret.substr(secret.size() - padding) == Bytes(padding, char(padding));
    if (!padded || secret.substr(16, secret.size() - 16 - padding) != password || (login_mode & ~0x101u) != mode || (login_mode & 1) != 1) return end(1017, "ORA-01017: invalid username/password; logon denied\n");
    if (verifier == 12 && cipher(key, ora::hex(said["AUTH_PBKDF2_SPEEDY_KEY"].c_str()), true).substr(16) != stretched_) complain("the stretched password");
    if (said["SESSION_CLIENT_CHARSET"] != "873" || said["AUTH_ALTER_SESSION"] != Bytes("ALTER SESSION SET TIME_ZONE='+00:00'") + '\0') complain("what the session is to be like");
    if (login_error && login_error != 28002) return end(login_error, login_text);
    const Bytes proof = cipher(key, Bytes("0123456789abcdef") + (lies ? "CLIENT_TO_SERVER" : "SERVER_TO_CLIENT"), false);
    return ora::u8(8) + ora::ub(3) + pair("AUTH_VERSION_STRING", "- Production") + pair("AUTH_VERSION_NO", std::to_string(release)) + pair("AUTH_SVR_RESPONSE", ora::to_hex(proof)) + end(login_error, login_text);
  }

  // --- Statements
  ora::Bind description(Reader& r) {
    ora::Bind b;
    b.type = r.u8();
    r.byte(1), r.zeros(2);
    b.size = uint32_t(r.ub());
    r.is(0);
    b.flags = r.ub();
    r.is(0), r.is(0);
    const uint64_t set = r.ub();
    b.form = r.u8();
    if (set != (b.form ? 873 : 0)) complain("the character set of a value");
    b.prefetch = uint32_t(r.ub());
    if (fv >= 8) r.is(0);
    return b;
  }
  void execute(Reader& r) {
    ora::Call c;
    c.options = uint32_t(r.ub());
    c.cursor = uint32_t(r.ub());
    const bool has_sql = r.u8();
    const uint64_t length = r.ub();
    if (has_sql != (length != 0) || has_sql != ((c.options & 1) != 0)) complain("whether there is a statement");
    r.byte(1), r.is(13), r.zeros(2), r.is(0);
    c.iterations = uint32_t(r.ub());
    r.is(0x7FFFFFFF);
    const bool has_binds = r.u8();
    const uint64_t binds = r.ub();
    r.zeros(5);
    const bool has_defines = r.u8();
    const uint64_t defines = r.ub();
    if (has_binds != (binds != 0) || has_defines != (defines != 0) || has_binds != ((c.options & 8) != 0) || has_defines != ((c.options & 0x10) != 0)) complain("what comes with a statement");
    r.is(0), r.byte(0), r.byte(1), r.byte(0), r.is(0), r.byte(0), r.is(0), r.is(0), r.byte(0), r.is(0), r.byte(0);
    if (fv >= 8) r.byte(0), r.is(0), r.byte(0), r.is(0), r.byte(0);
    if (fv >= 9) r.byte(0), r.is(0);
    if (has_sql) {
      c.sql = r.clr();
      if (c.sql.size() != length) complain("the length of a statement");
      r.is(1);
    } else {
      r.is(0);
    }
    const uint64_t times = r.ub();
    for (int i = 0; i < 5; ++i) r.is(0);
    c.query = r.ub() != 0;
    r.is(0), r.is(0x8000 * has_sql), r.is(0), r.is(0), r.is(0);
    if (times != (has_defines ? c.iterations : c.query ? 0 : 1)) complain("how often a statement is to run");
    const bool block = !(c.options & 0x8000);
    if (block && has_binds != ((c.options & 0x400) != 0)) complain("the flag for parameters of PL/SQL");
    for (uint64_t i = 0; i < defines && !r.bad; ++i) c.defines.push_back(description(r));
    for (uint64_t i = 0; i < binds && !r.bad; ++i) c.binds.push_back(description(r));
    if (!r.done() && binds) {
      r.byte(7);
      // Those that are too long for SQL come last. What a RETURNING clause fills does not come at all.
      const size_t returned = c.sql.find(" INTO ") != Bytes::npos && !block && c.sql.find("RETURNING") != Bytes::npos ? size_t(std::count(c.sql.begin() + long(c.sql.find(" INTO ")), c.sql.end(), ':')) : 0;
      for (const bool late : {false, true}) {
        for (size_t i = 0; i + returned < c.binds.size(); ++i) {
          ora::Bind& b = c.binds[i];
          if ((!block && b.size > (long_strings ? 32767u : 4000u)) != late) continue;
          b.given = true;
          if (b.type == ora::kClob || b.type == ora::kBlob) b.value = r.counted(), b.null = b.value.empty();
          else b.value = r.clr(&b.null);
          if (b.value.size() > b.size) complain("a value is longer than was said");
        }
      }
    }
    last = c;
    static const char* const kOwn[] = {"ALTER SESSION SET NLS_", "BEGIN DBMS_OUTPUT.ENABLE", "DECLARE l VARCHAR2(32767)"};
    for (const char* own : kOwn) {
      if (c.sql.compare(0, strlen(own), own) != 0) continue;
      if (sessions.count(own)) return reply(sessions[own]);
      if (own != kOwn[2]) return reply(end());
      return reply(read_output(c));
    }
    log.push_back((has_defines ? "DEFINE " + std::to_string(c.cursor) : c.sql) + (c.options & 0x100 ? " [commit]" : ""));
    const Bytes b = answer ? answer(c) : end();
    if (c.options & 0x100) in_transaction = false;
    reply(b);
  }
  // The block that reads DBMS_OUTPUT: lines that fit in one text, then one that does not.
  Bytes read_output(const ora::Call& c) {
    if (c.binds.size() != 4) complain("the block that reads the output");
    const size_t most = size_t(number_of(c.binds.at(0).value));
    std::string text, single;
    bool more = false;
    while (!output.empty()) {
      const std::string line = output.front();
      output.erase(output.begin());
      if (text.size() + line.size() + 1 > most) {
        single = line;
        more = true;
        break;
      }
      text += line + "\n";
    }
    const Bytes io = ora::u8(11) + ora::u8(0) + ora::ub(4) + ora::ub(0) + ora::ub(1) + ora::ub(0) + ora::ub(0) + ora::ub(0) + ora::u8(32) + ora::u8(16) + ora::u8(16) + ora::u8(16);
    return io + ora::row(ora::clr(text) + ora::sb(0) + ora::clr(single) + ora::sb(0) + ora::clr(more ? "1" : "0") + ora::sb(0)) + end();
  }
 public:
  static int64_t number_of(const Bytes& b) {   // whole numbers only
    if (b.empty() || b == Bytes(1, char(0x80))) return 0;
    const bool positive = uint8_t(b[0]) & 0x80;
    int pairs = positive ? uint8_t(b[0]) - 192 : uint8_t(~b[0]) - 192;
    uint64_t v = 0;
    for (size_t i = 1; pairs > 0; ++i, --pairs) v = v * 100 + (i < b.size() && uint8_t(b[i]) != 102 ? uint64_t(positive ? uint8_t(b[i]) - 1 : 101 - uint8_t(b[i])) : 0);
    return positive ? int64_t(v) : int64_t(0 - v);
  }
 private:
  void lob(Reader& r) {
    r.byte(1);
    const uint64_t size = r.ub();
    r.byte(0);
    const uint64_t extra = r.ub();
    r.is(0), r.is(0);
    const uint8_t a = r.u8();
    r.byte(0);
    const uint8_t b = r.u8();
    const uint32_t operation = uint32_t(r.ub());
    r.zeros(2);
    const uint64_t offset = r.ub(), second = r.ub();
    const bool has_amount = r.u8();
    r.zeros(6);
    Bytes where = r.raw(size_t(size));
    if (operation == 0x110) {
      if (size != 40 || extra != 10 || a != 1 || b != 1 || where != Bytes(40, '\0') || (second != 112 && second != 113)) complain("the shape of a new large object");
      const uint64_t set = r.ub();
      if (set != (offset == 2 ? national : 873)) complain("the character set of a new large object");
      const int id = 500 + int(lobs.size()) + freed;
      Lob l;
      l.temporary = true, l.text = second == 112, l.wide = second == 112 && (offset == 2 || charset != 873);
      lobs[id] = l;
      log.push_back("CREATE LOB");
      return reply(ora::u8(8) + locator(id) + ora::ub(873) + ora::u8(0) + end());
    }
    const int id = size == 40 ? int(num(where, 10, 2)) : 0;
    if (!lobs.count(id) || extra || a || b || second) return complain("a large object that does not exist"), r.at = r.b.size(), reply(end(22275, "ORA-22275: invalid LOB locator specified\n"));
    Lob& l = lobs[id];
    const size_t unit = l.wide ? 2 : 1;
    Bytes data;
    if (operation == 0x40) {
      r.byte(14);
      data = r.clr();
      if (offset != 1 || has_amount) complain("where to write");
      l.data = data;
      log.push_back("WRITE " + std::to_string(data.size()));
      return reply(ora::u8(8) + where + end());
    }
    const uint64_t amount = has_amount ? r.ub() : 0;
    switch (operation) {
      case 1: return reply(ora::u8(8) + where + ora::sb(int64_t(l.data.size() / unit)) + end());
      case 2: {
        if (l.file && !l.open) complain("reads a file that is not open");
        if (offset == 0) complain("reads from 0");
        data = l.data.substr(std::min(size_t(offset - 1) * unit, l.data.size()), size_t(amount) * unit);
        log.push_back("READ " + std::to_string(data.size()));
        return reply(ora::u8(14) + ora::clr(data, 5000) + ora::u8(8) + where + ora::sb(int64_t(data.size() / unit)) + end());
      }
      case 0x100:
        if (amount != 11) complain("opens a file to write");
        log.push_back("OPEN FILE");
        if (l.data == "gone") return reply(end(22288, "ORA-22288: file or LOB operation FILEOPEN failed\n"));
        l.open = true;
        return reply(ora::u8(8) + where + ora::sb(11) + end());
      case 0x200:
        log.push_back("CLOSE FILE");
        l.open = false;
        return reply(ora::u8(8) + where + end());
      default: complain("an operation on a large object: " + std::to_string(operation));
    }
  }

  Bytes in_, message_, pending_, after_flush_, stored_, mine_, stretched_;
  bool long_lengths_ = false, apart_ = false, logged_in_ = false, late_ = false, early_ = false, flushed_ = false;
  uint8_t sequence_ = 0;
  Waiting waiting_ = Waiting::Nothing;
};
