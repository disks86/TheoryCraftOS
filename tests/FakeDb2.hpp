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

// A pretend Db2 server for the tests, written from the DRDA standard and the answers of real servers that other clients' tests have recorded, and not from the
// driver: it reads what the driver sends byte by byte, notes everything that is not as it has to be (`complaints`), and answers from a script.
#pragma once
#include <stdint.h>
#include <string.h>
#include <algorithm>
#include <functional>
#include <list>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "Crypto/Crypto.hpp"

namespace fakedb2 {

using Bytes = std::string;

inline Bytes hex(const char* text) {
  Bytes out;
  int high = -1;
  for (; *text; ++text) {
    const char c = *text;
    const int v = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
    if (v < 0) continue;
    if (high < 0) high = v;
    else out += char(high * 16 + v), high = -1;
  }
  return out;
}
inline Bytes be(uint64_t v, int n) {
  Bytes b;
  for (int i = n - 1; i >= 0; --i) b += char(v >> (8 * i));
  return b;
}
inline Bytes le(uint64_t v, int n) {
  Bytes b;
  for (int i = 0; i < n; ++i) b += char(v >> (8 * i));
  return b;
}
inline uint64_t read_be(const Bytes& b, size_t at, int n) {
  uint64_t v = 0;
  for (int i = 0; i < n; ++i) v = (v << 8) | (at + i < b.size() ? uint8_t(b[at + i]) : 0);
  return v;
}

// ASCII in EBCDIC, code page 500 (from another implementation's tables).
inline Bytes ebcdic(const Bytes& text) {
  static const uint8_t kTable[128] = {
    0x00, 0x01, 0x02, 0x03, 0x37, 0x2D, 0x2E, 0x2F, 0x16, 0x05, 0x25, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F,
    0x10, 0x11, 0x12, 0x13, 0x3C, 0x3D, 0x32, 0x26, 0x18, 0x19, 0x3F, 0x27, 0x1C, 0x1D, 0x1E, 0x1F,
    0x40, 0x4F, 0x7F, 0x7B, 0x5B, 0x6C, 0x50, 0x7D, 0x4D, 0x5D, 0x5C, 0x4E, 0x6B, 0x60, 0x4B, 0x61,
    0xF0, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0x7A, 0x5E, 0x4C, 0x7E, 0x6E, 0x6F,
    0x7C, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xD1, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6,
    0xD7, 0xD8, 0xD9, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0x4A, 0xE0, 0x5A, 0x5F, 0x6D,
    0x79, 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x91, 0x92, 0x93, 0x94, 0x95, 0x96,
    0x97, 0x98, 0x99, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xC0, 0xBB, 0xD0, 0xA1, 0x07,
  };
  Bytes out;
  for (size_t i = 0; i < text.size(); ++i) {
    const uint8_t c = uint8_t(text[i]);
    if (c == 0xC3 && i + 1 < text.size() && uint8_t(text[i + 1]) == 0xA9) out += char(0x51), ++i;   // e with an acute accent
    else out += char(c < 128 ? kTable[c] : 0x6F);
  }
  return out;
}
inline Bytes from_ebcdic(const Bytes& text) {
  Bytes out;
  for (const char c : text) {
    char found = '?';
    for (int a = 0; a < 128; ++a)
      if (ebcdic(Bytes(1, char(a)))[0] == c) found = char(a);
    if (uint8_t(c) == 0x51) out += "\xC3\xA9";
    else out += found;
  }
  return out;
}

// A parameter of a message: length, code point, value.
inline Bytes param(uint16_t cp, const Bytes& value) { return be(value.size() + 4, 2) + be(cp, 2) + value; }
inline Bytes severity(int s) { return param(0x1149, be(s, 2)); }

// --- Diffie-Hellman with numbers of 32-bit digits, the slow way that is easy to see through.
using Number = std::vector<uint32_t>;   // least significant first
inline Number number_of(const Bytes& b) {
  Number n(b.size() / 4);
  for (size_t i = 0; i < n.size(); ++i) n[i] = uint32_t(read_be(b, b.size() - 4 * (i + 1), 4));
  return n;
}
inline Bytes bytes_of(const Number& n) {
  Bytes b;
  for (size_t i = n.size(); i-- > 0;) b += be(n[i], 4);
  return b;
}
inline bool below(const Number& a, const Number& b) {
  for (size_t i = a.size(); i-- > 0;)
    if (a[i] != b[i]) return a[i] < b[i];
  return false;
}
inline void add_mod(Number& a, const Number& b, const Number& m) {
  uint64_t carry = 0;
  for (size_t i = 0; i < a.size(); ++i) carry += uint64_t(a[i]) + b[i], a[i] = uint32_t(carry), carry >>= 32;
  if (!carry && below(a, m)) return;
  uint64_t borrow = 0;
  for (size_t i = 0; i < a.size(); ++i) {
    const uint64_t d = uint64_t(a[i]) - m[i] - borrow;
    a[i] = uint32_t(d), borrow = d >> 63;
  }
}
inline Number mul_mod(const Number& a, const Number& b, const Number& m) {
  Number r(a.size());
  for (size_t i = a.size() * 32; i-- > 0;) {
    add_mod(r, Number(r), m);
    if (b[i / 32] >> (i % 32) & 1) add_mod(r, a, m);
  }
  return r;
}
inline Bytes power(const Bytes& base, const Bytes& exponent, const Bytes& modulus) {
  const Number m = number_of(modulus), b = number_of(base);
  Number r(m.size());
  r[0] = 1;
  for (const char c : exponent)
    for (int bit = 7; bit >= 0; --bit) {
      r = mul_mod(r, r, m);
      if (c >> bit & 1) r = mul_mod(r, b, m);
    }
  return bytes_of(r);
}
struct Group {
  Bytes prime, generator;
};
inline const Group& group(bool aes) {
  static const Group kDes = {hex("C62112D7 3EE613F0 947AB31F 0F6846A1 BFF5B3A4 CA0D60BC 1E4C7A0D 8C16B3E3"), hex("4690FA1F 7B9E1D44 42C86C91 14603FDE CF071EDC EC5F626E 21E256AE D9EA34E4")};
  static const Group kAes = {hex("F24F6315 0EAA97CC E78F5710 C45FAFBE B71CF6A8 724F6314 0EAA97CC E78F5710 C45FAFBE B71CF6A8 724F6313 08E32B26 EA159488 9CBBFC91 F6DF7524 352EF979"),
                             hex("E8CE9E08 44C67A00 9FB7843C D945A058 935DA51B 028A49E5 A91F831B 78364491 CD0E0A8F 72345DF8 07695499 26FD16EC D6F68594 81647CA9 EFB2BAAC 7BC09A92")};
  return aes ? kAes : kDes;
}
inline Bytes sha1(const Bytes& b) {
  uint8_t out[20];
  crypto::hash(crypto::HashKind::Sha1, ConstByteView(reinterpret_cast<const uint8_t*>(b.data()), b.size()), out);
  return Bytes(reinterpret_cast<char*>(out), 20);
}
// Takes off the encryption and the padding. "(bad)" when the padding is wrong.
inline Bytes decrypt(bool aes, const Bytes& shared, const Bytes& start, Bytes data) {
  const size_t block = aes ? 16 : 8;
  if (data.empty() || data.size() % block) return "(bad)";
  const ByteView view(reinterpret_cast<uint8_t*>(data.data()), data.size());
  const uint8_t* iv = reinterpret_cast<const uint8_t*>(start.data());
  if (aes) {
    const Bytes a = sha1(shared.substr(0, 32)), b = sha1(shared.substr(32));
    Bytes key = a.substr(0, 12);
    for (int i = 0; i < 8; ++i) key += char(a[12 + i] ^ b[i]);
    key += b.substr(8);
    crypto::Aes cipher;
    if (!cipher.set_key(ConstByteView(reinterpret_cast<const uint8_t*>(key.data()), 32))) return "(bad)";
    cipher.cbc(iv, view, true);
  } else {
    crypto::Des cipher;
    cipher.set_key(reinterpret_cast<const uint8_t*>(shared.data()) + 12);
    cipher.cbc(iv, view, true);
  }
  const size_t pad = uint8_t(data.back());
  if (pad == 0 || pad > block) return "(bad)";
  for (size_t i = 0; i < pad; ++i)
    if (uint8_t(data[data.size() - 1 - i]) != pad) return "(bad)";
  return data.substr(0, data.size() - pad);
}

// --- What the script is made of

// A value as it is in a row.
struct Value {
  bool null = false;
  Bytes bytes;      // in the row, without the byte that says whether it is NULL
  Bytes object;     // what comes behind the rows
  bool external = false;
};
inline Value null() { Value v; v.null = true; return v; }
inline Value raw(const Bytes& b) { Value v; v.bytes = b; return v; }
inline Value text(const Bytes& b) { return raw(be(b.size(), 2) + b); }          // as VARCHAR is
inline Value wide_text(const Bytes& b) { return raw(be(b.size() / 2, 2) + b); }   // as VARGRAPHIC is: its length is in characters

struct Column {
  Bytes name;
  uint16_t sqltype;       // odd: can be NULL
  uint8_t type;           // that of DRDA
  uint16_t length;        // the two bytes behind it
  uint64_t size = 0;      // for the SQLDA
  uint16_t precision = 0, scale = 0, ccsid = 1208;
  uint32_t own_ccsid = 0;        // not 0: described by a triplet of its own
  uint8_t own_character = 1;
};

struct Ca {
  Ca() = default;
  Ca(int32_t c, const Bytes& s, const Bytes& t) : code(c), state(s), tokens(t) {}
  int32_t code = 0;
  Bytes state = "00000", tokens;    // between tokens: 0xFF
  int32_t rows = 0;
  Bytes warnings = "           ";
  Bytes product = "SQLRI01F";
  Bytes diagnostics;                // SQLDIAGGRP, when not empty
};

struct Answer {
  std::vector<Column> columns;
  std::vector<std::vector<Value>> rows;
  std::vector<Column> inputs;
  Ca prepare, result;               // of the two steps; below zero: they fail
  Ca end;                           // what the last row is followed by: +100, or an error in the middle
  bool ends = true;                 // the server closes the query itself at the end
  bool stays_open = false;          // says that there are no more rows, as often as it is asked, and waits to be closed (a real server does that for the results of a procedure)
  size_t block = 32000;             // how many bytes of rows come at a time
  int first_blocks = 1;             // how many of them with the OPNQRY
  bool waits = false;               // does not answer before it is interrupted
  bool waits_later = false;         // the same, for the second block
  std::vector<Answer> results;      // of a procedure
  std::vector<Column> outputs;      // its parameters
  std::vector<Value> output;
  Bytes instead;                    // a reply message to fail with, whole: code point and body
  bool rolled_back = false;         // with an ABNUOWRM
  bool no_input_describe = false;
};

// What was sent for a parameter.
struct Sent {
  uint8_t type;
  uint16_t length;
  bool null;
  Bytes bytes;
  bool external = false;
};

struct Object {
  uint8_t kind;
  uint16_t number, cp;
  Bytes body;
};

class FakeDb2;

// One connection to the server.
struct Session {
  explicit Session(FakeDb2& s) : server(s) {}
  FakeDb2& server;
  Bytes in, out;
  std::vector<Object> chain;
  bool continues = false;           // the last DSS said that more come
  uint8_t last_format = 0;
  uint16_t last_number = 0;
  int step = 0;                     // of the login: 1 after EXCSAT, 2 after ACCSEC, 3 open
  bool aes = false;
  uint16_t mechanism = 0;
  Bytes client_key, server_key;
  bool waiting = false;
  uint16_t waiting_number = 0;
  bool in_work = false;             // something was done since the last COMMIT or ROLLBACK

  struct Open {
    const Answer* answer;
    Bytes rows;
    std::vector<std::pair<size_t, Bytes>> objects;   // with where in `rows` the row that they are of ends
    size_t at = 0;
    uint16_t number = 0;
    Bytes package, instance;
    bool waits = false;
  };
  std::list<Open> open;
  std::map<size_t, size_t> reference_at;   // how far each large object was read
  const Answer* prepared = nullptr;
  Bytes prepared_sql;

  void feed(const uint8_t* data, size_t size);
  void run();
  bool command(size_t& at);
  bool login(const Object& o);
  void write_rows(Open& q, uint16_t number, int blocks);
  bool execute(size_t& at, bool query);
  // The answer that is being put together.
  std::vector<Object> replies;
  void reply(uint16_t number, uint16_t cp, const Bytes& body) { replies.push_back({2, number, cp, body}); }
  void data(uint16_t number, uint16_t cp, const Bytes& body) { replies.push_back({3, number, cp, body}); }
  void flush();
};

class FakeDb2 {
 public:
  // How it is set up.
  Bytes product = "SQL11058", server_class = "QDB2/LINUXX8664", types_name = "QTDSQLX86";
  bool little = true;
  bool hex_float = false;
  uint16_t single = 1208, mixed = 1208, graphic = 1200;
  int security_level = 9, sql_level = 11;
  bool unicode = true;
  bool knows_aes = true;                        // else ENCALG is an unknown parameter for it
  bool aes_wrong_value = false;                 // else says so with a VALNSPRM
  std::vector<uint16_t> mechanisms = {9, 7, 3};
  Bytes user = "db2inst1", password = "s3cr\xC3\xA9t", database = "SAMPLE";
  int check_code = 0;                           // a SECCHKCD to refuse everybody with
  Bytes token = hex("0102030405060708");        // for interrupts; empty: it has none
  bool interrupts = true;                       // does what it is told by them
  bool repeats_types = false;                   // says the types again before every answer
  Bytes database_error;                         // an SQLCARD to fail with in place of opening the database
  bool unknown_at_once = false;                 // the unknown database is found out at ACCSEC
  std::map<Bytes, Answer> answers;              // by the statement
  std::function<Answer(FakeDb2&, const Bytes&)> otherwise;
  Ca commit;                                    // how a COMMIT goes
  Bytes references_of;                          // what a GETNXTCHK reads from
  size_t reference_piece = 1000;

  // What happened.
  std::vector<Bytes> complaints;
  std::vector<Bytes> log;                       // "PREPARE ...", "OPEN", "EXECUTE", "COMMIT", ...
  std::vector<Sent> sent;                       // the parameters of the last statement
  std::map<Bytes, Bytes> login;
  std::vector<int> tried;                       // mechanisms, with 100 added for AES
  std::list<Session> sessions;
  std::vector<std::vector<size_t>> objects_at;   // where the objects of each answer start in `out`
  int bound = 0;                                // sections of packages
  size_t segment = 32767;                       // the longest piece of a DSS
  bool by_the_end = false;                      // long objects have no length
  std::function<void()> on_wait, on_fetch;
  bool refuses_binding = false;
  bool silent = false;                          // says nothing at all
  bool dropped = false;                         // the connection ends where the bytes do

  void complain(const Bytes& what) { complaints.push_back(what); }
  void expect(bool holds, const Bytes& what) {
    if (!holds) complain(what);
  }
  Session* connect() {
    sessions.emplace_back(*this);
    return &sessions.back();
  }

  // --- Numbers and text as this server has them
  Bytes number(uint64_t v, int n) const { return little ? le(v, n) : be(v, n); }
  Bytes name(const Bytes& t) const { return unicode ? t : ebcdic(t); }
  Bytes plain(const Bytes& t) const { return single == 500 || single == 37 ? ebcdic(t) : t; }
  // One of the two strings of a pair: the first is mixed text, the second of single bytes.
  Bytes pair(const Bytes& t) const {
    const Bytes one = be(plain(t).size(), 2) + plain(t);
    return single == mixed ? one + be(0, 2) : be(0, 2) + one;
  }

  Bytes ca(const Ca& c) const {
    if (c.code == 0 && c.rows == 0 && c.warnings == "           ") return Bytes(1, '\xFF');
    Bytes b(1, '\0');
    b += number(uint32_t(c.code), 4) + plain(c.state) + plain(c.product);
    b += '\0';
    if (sql_level < 7) b += plain("SAMPLE            ");
    for (int i = 0; i < 6; ++i) b += number(i == 2 ? uint32_t(c.rows) : 0, 4);
    b += plain(c.warnings);
    if (sql_level >= 7) b += be(0, 2);
    Bytes tokens;
    for (const char t : c.tokens) tokens += t == '\xFF' ? Bytes(1, t) : plain(Bytes(1, t));
    b += be(0, 2) + be(tokens.size(), 2) + tokens;
    if (sql_level >= 7) b += c.diagnostics.empty() ? Bytes(1, '\xFF') : c.diagnostics;
    return b;
  }

  Bytes da(const Ca& c, const std::vector<Column>& columns) const {
    const bool luw = product.substr(0, 3) == "SQL";
    Bytes b = ca(c);
    if (luw) b += Bytes(1, '\xFF');
    else b += Bytes(1, '\0') + Bytes(12, '\0') + be(0, 2) + be(0, 4) + Bytes(6, '\0');
    b += number(columns.size(), 2);
    for (const Column& k : columns) {
      b += number(k.precision, 2) + number(k.scale, 2) + number(k.size, 8) + number(k.sqltype, 2) + be(k.ccsid, 2);
      if (luw) b += Bytes(8, '\0') + "\x08" + Bytes(1, '\0');
      else b += Bytes(8, '\0');
      b += '\0';
      b += number(k.name.empty() ? 1 : 0, 2) + pair(k.name) + pair("") + pair("");
      b += luw ? Bytes(3, '\xFF') : Bytes(2, '\xFF');
    }
    return b;
  }

  static Bytes description(const std::vector<Column>& columns) {
    Bytes b, entries;
    uint8_t own = 1;
    for (const Column& k : columns) {
      uint8_t id = k.type;
      if (k.own_ccsid || k.own_character != 1) {
        id = own++;
        b += hex("07 78 00 05 01 01") + char(k.type);
        b += hex("0C 70") + char(id) + Bytes(1, '\x10') + be(k.own_ccsid, 4) + char(k.own_character) + Bytes(1, '\x01') + be(k.length, 2);
      }
      entries += char(id), entries += be(k.length, 2);
    }
    for (size_t at = 0; at == 0 || at < entries.size(); at += 252) {
      const Bytes part = entries.substr(at, 252);
      b += char(part.size() + 3), b += at ? '\x7F' : '\x76', b += at ? '\0' : '\xD0', b += part;
    }
    return b + hex("09 71 E0 54 00 01 D0 00 01  06 71 F0 E0 00 00");
  }
  static bool may_be_null(const Column& k) { return k.type & 1; }
};

// --- The server's side of the conversation

inline void Session::feed(const uint8_t* bytes, size_t size) {
  in.append(reinterpret_cast<const char*>(bytes), size);
  while (in.size() >= 6) {
    const uint32_t length = uint32_t(read_be(in, 0, 2));
    server.expect(uint8_t(in[2]) == 0xD0, "the DSS does not begin with D0");
    Object o;
    size_t end = length;
    const bool split = length == 0xFFFF;
    Bytes content;
    if (split) {
      if (in.size() < 32767) return;
      content = in.substr(6, 32761);
      end = 32767;
      for (bool more = true; more;) {
        if (in.size() < end + 2) return;
        const uint32_t word = uint32_t(read_be(in, end, 2)), n = word & 0x7FFF;
        more = word & 0x8000;
        server.expect(n > 2 && (!more || n == 32767), "a piece of a DSS is of the wrong size");
        if (in.size() < end + n) return;
        content += in.substr(end + 2, n - 2);
        end += n;
      }
    } else {
      server.expect(length >= 10 && length <= 32767, "the length of a DSS is wrong");
      if (in.size() < length) return;
      content = in.substr(6, length - 6);
    }
    const uint8_t format = uint8_t(in[3]);
    o.kind = format & 15;
    o.number = uint16_t(read_be(in, 4, 2));
    server.expect((format & 0xA0) == 0 && (o.kind == 1 || o.kind == 3), "the kind of a DSS is wrong");
    if (continues) {
      const bool same = last_format & 0x10;
      server.expect(same ? o.number == last_number && o.kind == 3 : o.number == uint16_t(last_number + 1) && o.kind == 1, "the numbers of a chain are wrong");
    } else {
      server.expect(o.kind == 1 && o.number >= 1, "a chain does not begin with a command");
    }
    const uint32_t inner = uint32_t(read_be(content, 0, 2));
    o.cp = uint16_t(read_be(content, 2, 2));
    if (inner & 0x8000) {
      server.expect(inner == 0x8008 && split && read_be(content, 4, 4) == content.size() - 8, "the long length of an object is wrong");
      o.body = content.substr(8);
    } else {
      server.expect(inner == content.size(), "the length of an object is not that of its DSS");
      o.body = content.substr(4);
    }
    continues = format & 0x40;
    server.expect(continues || !(format & 0x10), "the last of a chain says that its number goes on");
    last_format = format, last_number = o.number;
    chain.push_back(o);
    in.erase(0, end);
    if (!continues) run();
  }
}

// The parameters of a command. Complains about those it does not know, and about ones that are there twice.
inline std::map<uint16_t, Bytes> parameters(FakeDb2& server, const Bytes& body, std::set<uint16_t> known, const Bytes& who) {
  std::map<uint16_t, Bytes> found;
  for (size_t at = 0; at < body.size();) {
    size_t length = size_t(read_be(body, at, 2));
    const uint16_t cp = uint16_t(read_be(body, at + 2, 2));
    if (length == 0x8008) {   // the length proper, without what is before the content, comes next
      length = size_t(read_be(body, at + 4, 4));
      server.expect(length > 0x7FFB && length <= body.size() - at - 8, who + ": the long length of a parameter is wrong");
      found[cp] = body.substr(at + 8, length);
      at += length + 8;
      continue;
    }
    if (length < 4 || length > body.size() - at) {
      server.complain(who + ": the length of a parameter is wrong");
      break;
    }
    const bool twice = cp == 0x11DC && found.count(cp);   // (a user and a password)
    if (twice) found[0xFFFF] = body.substr(at + 4, length - 4);
    else server.expect(!found.count(cp), who + ": a parameter is there twice");
    if (!twice) found[cp] = body.substr(at + 4, length - 4);
    if (!known.count(cp)) server.complain(who + ": does not have the parameter " + std::to_string(cp));
    at += length;
  }
  return found;
}

inline void Session::flush() {
  std::vector<size_t> where;
  for (size_t i = 0; i < replies.size(); ++i) {
    const Object& o = replies[i];
    const bool last = i + 1 == replies.size();
    const uint8_t format = uint8_t(o.kind | (last ? 0 : 0x40) | (!last && replies[i + 1].number == o.number ? 0x10 : 0));
    where.push_back(out.size());
    const bool longer = o.body.size() + 10 > server.segment;
    Bytes content;
    if (!longer) content = be(o.body.size() + 4, 2) + be(o.cp, 2) + o.body;
    else if (server.by_the_end) content = be(0x8004, 2) + be(o.cp, 2) + o.body;
    else content = be(0x8008, 2) + be(o.cp, 2) + be(o.body.size(), 4) + o.body;
    if (content.size() + 6 <= server.segment) {
      out += be(content.size() + 6, 2) + '\xD0' + char(format) + be(o.number, 2) + content;
      continue;
    }
    out += be(0x8000 | server.segment, 2) + '\xD0' + char(format) + be(o.number, 2) + content.substr(0, server.segment - 6);
    for (size_t at = server.segment - 6; at < content.size();) {
      const size_t n = std::min(content.size() - at, server.segment - 2);
      out += be((n + 2) | (at + n < content.size() ? 0x8000 : 0), 2) + content.substr(at, n);
      at += n;
    }
  }
  server.objects_at.push_back(where);
  replies.clear();
}

inline void Session::run() {
  for (size_t at = 0; at < chain.size();)
    if (!command(at)) break;
  chain.clear();
  if (server.silent) replies.clear();
  if (!replies.empty()) flush();
}

inline bool Session::login(const Object& o) {
  const auto word = [&](const Bytes& t) { return server.unicode && step ? t : from_ebcdic(t); };
  const auto padded_word = [&](const Bytes& t) {   // without the blanks at its end
    const Bytes w = word(t);
    return w.substr(0, w.find_last_not_of(' ') + 1);
  };
  if (o.cp == 0x1041) {
    auto p = parameters(server, o.body, {0x115E, 0x116D, 0x115A, 0x1404, 0x1147}, "EXCSAT");
    server.expect(step == 0 && chain.size() == 1, "EXCSAT is not the first");
    server.login["program"] = from_ebcdic(p[0x115E]);
    const Bytes levels = p[0x1404];
    std::map<uint16_t, uint16_t> wanted;
    for (size_t i = 0; i + 4 <= levels.size(); i += 4) wanted[uint16_t(read_be(levels, i, 2))] = uint16_t(read_be(levels, i + 2, 2));
    server.expect(wanted[0x1403] >= 7 && wanted[0x2407] >= 7 && wanted[0x240F] >= 7 && wanted[0x1440] >= 7 && wanted[0x1474] == 5 && wanted[0x1C08] == 1208, "the levels of the managers are wrong");
    Bytes mine;
    for (const auto& [manager, level] : wanted) {
      uint16_t l = level;
      if (manager == 0x2407) l = std::min<uint16_t>(l, uint16_t(server.sql_level));
      if (manager == 0x1440) l = uint16_t(server.security_level);
      if (manager == 0x1C08) l = server.unicode ? 1208 : 0;
      mine += be(manager, 2) + be(l, 2);
    }
    reply(o.number, 0x1443, param(0x115E, ebcdic("db2inst1  db2agent 00005FA0")) + param(0x1404, mine) + param(0x1147, ebcdic(server.server_class)) + param(0x116D, ebcdic("DB2")) +
                                param(0x115A, ebcdic(server.product)));
    step = 1;
    return true;
  }
  if (o.cp == 0x106D) {
    auto p = parameters(server, o.body, {0x11A2, 0x2110, 0x11DC, 0x1909}, "ACCSEC");
    server.expect(step == 1 && p[0x11A2].size() == 2, "ACCSEC is wrong");
    server.expect(p[0x2110].size() >= 18, "the name of the database is not filled up to 18 characters");
    mechanism = uint16_t(read_be(p[0x11A2], 0, 2));
    aes = p.count(0x1909);
    if (aes) server.expect(p[0x1909] == be(2, 2), "ENCALG is not AES");
    server.tried.push_back(mechanism + (aes ? 100 : 0));
    server.login["database"] = padded_word(p[0x2110]);
    if (server.unknown_at_once) {
      reply(o.number, 0x2211, severity(8) + param(0x2110, p[0x2110]));
      return false;
    }
    if (aes && !server.knows_aes) {
      if (server.aes_wrong_value) reply(o.number, 0x1252, severity(8) + param(0x000C, be(0x1909, 2)));
      else reply(o.number, 0x1251, severity(8) + param(0x000C, be(0x1909, 2)));
      return false;
    }
    const bool encrypted = mechanism == 9 || mechanism == 7;
    Bytes list;
    for (const uint16_t m : server.mechanisms) list += be(m, 2);
    if (std::find(server.mechanisms.begin(), server.mechanisms.end(), mechanism) == server.mechanisms.end()) {
      data(o.number, 0x14AC, param(0x11A2, list));
      replies.back().kind = 2;
      return true;
    }
    Bytes answer = param(0x11A2, be(mechanism, 2));
    if (encrypted) {
      client_key = p[0x11DC];
      server.expect(client_key.size() == (aes ? 64u : 32u), "the key has the wrong size");
      const Group& g = group(aes);
      const Bytes secret = hex("010001");
      server_key = power(g.generator, secret, g.prime);
      if (aes) answer += param(0x1909, be(2, 2));
      answer += param(0x11DC, server_key);
      server.login["shared"] = power(client_key, secret, g.prime);
    } else {
      server.expect(!p.count(0x11DC), "a key without encryption");
    }
    reply(o.number, 0x14AC, answer);
    return true;
  }
  if (o.cp == 0x106E) {
    auto p = parameters(server, o.body, {0x11A2, 0x2110, 0x11DC, 0xFFFF, 0x11A0, 0x11A1}, "SECCHK");
    server.expect(p[0x11A2] == be(mechanism, 2), "SECCHK is for another mechanism");
    if (server.product.substr(0, 3) != "DSN") server.expect(padded_word(p[0x2110]) == server.login["database"], "SECCHK names another database");
    else server.expect(!p.count(0x2110), "SECCHK names the database, which Db2 for z/OS does not take");
    Bytes user, password;
    const Bytes& shared = server.login["shared"];
    if (mechanism == 9) {
      const Bytes start = aes ? server_key.substr(24, 16) : server_key.substr(12, 8);
      user = word(decrypt(aes, shared, start, p[0x11DC]));
      password = word(decrypt(aes, shared, start, p[0xFFFF]));
      server.expect(p.count(0xFFFF) && !p.count(0x11A0) && !p.count(0x11A1), "SECCHK has the wrong parameters");
    } else if (mechanism == 7) {
      const Bytes start = aes ? server_key.substr(24, 16) : (p[0x11A0] + Bytes(8, '\0')).substr(0, 8);
      user = word(p[0x11A0]);
      password = word(decrypt(aes, shared, start, p[0x11DC]));
    } else {
      server.expect(mechanism == 4 ? !p.count(0x11A1) : p.count(0x11A1) == 1, "SECCHK has the wrong parameters");
      user = word(p[0x11A0]), password = word(p[0x11A1]);
    }
    server.login["user"] = user, server.login["password"] = password;
    int code = server.check_code;
    if (!code && user != server.user) code = 0x13;
    if (!code && mechanism != 4 && password != server.password) code = 0x0F;
    reply(o.number, 0x1219, severity(code ? 8 : 0) + param(0x11A4, Bytes(1, char(code))));
    return code == 0;
  }
  if (o.cp == 0x2001) {
    auto p = parameters(server, o.body, {0x2110, 0x210F, 0x112E, 0x002F, 0x2135, 0x0035}, "ACCRDB");
    server.expect(p[0x210F] == be(0x2407, 2) && word(p[0x002F]) == "QTDSQLX86" && word(p[0x112E]).substr(0, 3) == "SQL" && word(p[0x112E]).size() == 8, "ACCRDB is wrong");
    server.expect(p[0x2135].size() == 19 && p[0x2135].substr(0, 13) == hex("d5c6f0f0f0f0f0f1 2e c3f0c1f5"), "the correlation token is wrong");
    server.expect(p[0x0035] == hex("0006119c04b8 0006119d04b0 0006119e04b8"), "the code pages are wrong");
    server.login["database"] = padded_word(p[0x2110]);
    if (!server.database_error.empty()) {
      data(o.number, 0x2408, server.database_error);
      return false;
    }
    if (server.login["database"] != server.database) {
      reply(o.number, 0x2211, severity(8) + param(0x2110, p[0x2110]));
      return false;
    }
    Bytes answer = severity(0) + param(0x112E, server.name(server.product)) + param(0x002F, server.name(server.types_name)) +
                   param(0x0035, param(0x119C, be(server.single, 2)) + param(0x119D, be(server.graphic, 2)) + param(0x119E, be(server.mixed, 2)));
    if (!server.token.empty()) answer += param(0x2103, server.token);
    reply(o.number, 0x2201, answer);
    step = 3;
    return true;
  }
  return false;
}

inline bool Session::command(size_t& at) {
  const Object o = chain[at++];
  if (o.cp == 0x1041 || o.cp == 0x106D || o.cp == 0x106E || o.cp == 0x2001) return login(o);
  if (o.cp == 0x2003) {   // INTRDBRQS
    auto p = parameters(server, o.body, {0x2110, 0x2103}, "INTRDBRQS");
    server.log.push_back("INTERRUPT");
    server.expect(step == 1 && o.number == 2 && p[0x2103] == server.token, "the interrupt is wrong");
    for (Session& s : server.sessions) {
      if (!s.waiting || !server.interrupts) continue;
      s.waiting = false;
      Ca c;
      c.code = -952, c.state = "57014";
      s.data(s.waiting_number, 0x2408, server.ca(c));
      s.flush();
    }
    reply(o.number, 0x124B, severity(0));
    return true;
  }
  if (step != 3) {
    server.complain("a command before the login");
    return false;
  }
  const auto types = [&] {
    if (!server.repeats_types) return;
    data(o.number, 0x002F, server.name(server.types_name));
    data(o.number, 0x0035, param(0x119C, be(server.single, 2)) + param(0x119D, be(server.graphic, 2)) + param(0x119E, be(server.mixed, 2)));
  };
  const auto is_package = [&](const Bytes& p) {
    Bytes expected = server.database;
    expected.resize(18, ' ');
    expected += "NULLID            SYSSH200          ";
    server.expect(p == server.name(expected) + "SYSLVL01" + be(1, 2), "the package is wrong");
  };
  switch (o.cp) {
    case 0x200D: {   // PRPSQLSTT
      auto p = parameters(server, o.body, {0x2113, 0x2116}, "PRPSQLSTT");
      is_package(p[0x2113]);
      server.expect(p[0x2116] == "\xF1", "PRPSQLSTT does not ask for the description");
      if (at >= chain.size() || chain[at].cp != 0x2414) {
        server.complain("PRPSQLSTT without a statement");
        return false;
      }
      const Bytes s = chain[at++].body;
      const size_t n = size_t(read_be(s, 1, 4));
      server.expect(s.size() == n + 6 && s[0] == 0 && s.back() == '\xFF', "SQLSTT is wrong");
      prepared_sql = s.substr(5, n);
      server.log.push_back("PREPARE " + prepared_sql);
      server.sent.clear();
      if (!server.answers.count(prepared_sql)) {
        if (server.otherwise) {
          server.answers[prepared_sql] = server.otherwise(server, prepared_sql);
        } else {
          Answer a;
          a.prepare.code = -204, a.prepare.state = "42704", a.prepare.tokens = "NOT.SCRIPTED";
          server.answers[prepared_sql] = a;
        }
      }
      prepared = &server.answers[prepared_sql];
      types();
      if (prepared->prepare.code < 0) {
        data(o.number, 0x2408, server.ca(prepared->prepare));
        if (prepared->rolled_back) reply(o.number, 0x220D, severity(8) + param(0x2115, Bytes(1, '\x02')));
        return false;
      }
      if (!prepared->instead.empty() && prepared->columns.empty() && prepared->block == 0) {
        reply(o.number, uint16_t(read_be(prepared->instead, 0, 2)), prepared->instead.substr(2));
        return false;
      }
      data(o.number, 0x2411, server.da(prepared->prepare, prepared->columns));
      return true;
    }
    case 0x2008: {   // DSCSQLSTT
      auto p = parameters(server, o.body, {0x2113, 0x2146}, "DSCSQLSTT");
      is_package(p[0x2113]);
      server.expect(p[0x2146] == "\x01", "DSCSQLSTT is not about the parameters");
      if (prepared->no_input_describe) reply(o.number, 0x1250, severity(8) + param(0x000C, be(0x2008, 2)));
      else data(o.number, 0x2411, server.da(Ca(), prepared->inputs));
      return true;
    }
    case 0x200C: return execute(at, true);
    case 0x200B: return execute(at, false);
    case 0x2006: {   // CNTQRY
      auto p = parameters(server, o.body, {0x2113, 0x2114, 0x215B, 0x2148, 0x214C}, "CNTQRY");
      server.log.push_back("FETCH");
      if (server.on_fetch) server.on_fetch();
      for (Open& q : open)
        if (q.package == p[0x2113] && q.instance == p[0x215B]) {
          server.expect(o.number == q.number, "CNTQRY has another number than the OPNQRY");
          server.expect(p[0x2148] == "\x02", "CNTQRY does not ask for the large objects");
          types();
          if (q.waits) {
            waiting = true, waiting_number = o.number;
            return false;
          }
          write_rows(q, o.number, 1);
          return true;
        }
      server.complain("CNTQRY for a query that is not open");
      reply(o.number, 0x2202, severity(8) + param(0x2113, p[0x2113]));
      return false;
    }
    case 0x2005: {   // CLSQRY
      auto p = parameters(server, o.body, {0x2113, 0x215B}, "CLSQRY");
      server.log.push_back("CLOSE");
      for (auto q = open.begin(); q != open.end(); ++q)
        if (q->package == p[0x2113] && q->instance == p[0x215B]) {
          server.expect(o.number == q->number, "CLSQRY has another number than the OPNQRY");
          open.erase(q);
          data(o.number, 0x2408, server.ca(Ca()));
          return true;
        }
      server.complain("CLSQRY for a query that is not open");
      return false;
    }
    case 0x2015: {   // GETNXTCHK
      auto p = parameters(server, o.body, {0x2113, 0x215B, 0x214F, 0x214E}, "GETNXTCHK");
      server.log.push_back("MORE");
      server.expect(p[0x214F].size() == 8 && p[0x214E].size() == 8, "GETNXTCHK is wrong");
      const size_t from = size_t(read_be(p[0x214F], 4, 4));
      if (server.references_of.size() <= from) {
        server.complain("GETNXTCHK for nothing");
        return false;
      }
      const size_t done = reference_at[from];
      const size_t n = std::min(server.reference_piece, server.references_of.size() - done);
      const bool last = done + n == server.references_of.size();
      data(o.number, 0x146C, Bytes(1, '\0') + server.references_of.substr(done, n));
      reply(o.number, 0x2214, severity(4) + param(0x2163, Bytes(1, last ? '\xF1' : '\xF0')));
      reference_at[from] = last ? 0 : done + n;
      return true;
    }
    case 0x200E:
    case 0x200F: {
      server.expect(o.body.empty(), "RDBCMM has parameters");
      server.log.push_back(o.cp == 0x200E ? "COMMIT" : "ROLLBACK");
      in_work = false;
      const bool bad = o.cp == 0x200E && server.commit.code < 0;
      reply(o.number, 0x220C, severity(4) + param(0x2115, Bytes(1, o.cp == 0x200E && !bad ? '\x01' : '\x02')));
      data(o.number, 0x2408, server.ca(o.cp == 0x200E ? server.commit : Ca()));
      return true;
    }
    case 0x2002: {   // BGNBND
      auto p = parameters(server, o.body, {0x2112, 0x2124, 0x2132}, "BGNBND");
      server.expect(p[0x2112].size() == 62 && p[0x2124] == be(0x2442, 2) && p[0x2132] == be(0x2417, 2), "BGNBND is wrong");
      server.log.push_back("BIND");
      if (server.refuses_binding) {
        Ca no;
        no.code = -567, no.state = "42501", no.tokens = "U\xFF" "BINDADD";
        data(o.number, 0x2408, server.ca(no));
        return false;
      }
      data(o.number, 0x2408, server.ca(Ca()));
      return true;
    }
    case 0x2004: {   // BNDSQLSTT
      auto p = parameters(server, o.body, {0x2113}, "BNDSQLSTT");
      ++server.bound;
      if (at >= chain.size() || chain[at].cp != 0x2414) server.complain("BNDSQLSTT without a statement");
      else server.expect(chain[at++].body.substr(5).find("DECLARE SQL_CURSH200C" + std::to_string(read_be(p[0x2113], 62, 2)) + " CURSOR WITH HOLD FOR STATEMENT") == 0, "the cursor of a section is wrong");
      data(o.number, 0x2408, server.ca(Ca()));
      return true;
    }
    case 0x2009: {   // ENDBND
      auto p = parameters(server, o.body, {0x2112, 0x2127}, "ENDBND");
      server.expect(p[0x2127] == be(65, 2), "ENDBND is wrong");
      data(o.number, 0x2408, server.ca(Ca()));
      for (auto& [sql, answer] : server.answers) (void)sql, answer.prepare = Ca();
      return true;
    }
    default:
      server.complain("the command " + std::to_string(o.cp) + " is not known");
      reply(o.number, 0x1250, severity(8) + param(0x000C, be(o.cp, 2)));
      return false;
  }
}

// Puts the next blocks of a query into the answer.
inline void Session::write_rows(Open& q, uint16_t number, int blocks) {
  const Answer& a = *q.answer;
  for (; blocks > 0 && q.at < q.rows.size(); --blocks) {
    const size_t n = std::min(a.block, q.rows.size() - q.at);
    data(number, 0x241B, q.rows.substr(q.at, n));
    q.at += n;
    while (!q.objects.empty() && q.objects.front().first <= q.at) {
      data(number, 0x146C, q.objects.front().second);
      q.objects.erase(q.objects.begin());
    }
  }
  if (q.at == q.rows.size() && a.stays_open) {
    Ca none;
    none.code = 100, none.state = "02000";
    data(number, 0x241B, server.ca(none) + '\xFF');
    return;
  }
  if (q.at < q.rows.size() || (!a.ends && a.end.code >= 0)) {
    q.waits = a.waits_later;
    if (q.at == q.rows.size() && !a.ends) {   // (some say it in a row without values, and wait to be closed)
      Ca none;
      none.code = 100, none.state = "02000";
      data(number, 0x241B, server.ca(none) + '\xFF');
      reply(number, 0x220B, severity(4));
      open.remove_if([&](const Open& o) { return &o == &q; });
    }
    return;
  }
  Ca end = a.end;
  if (end.code == 0) end.code = 100, end.state = "02000";
  reply(number, 0x220B, severity(end.code < 0 ? 8 : 4));
  data(number, 0x2408, server.ca(end));
  open.remove_if([&](const Open& o) { return &o == &q; });
}

// OPNQRY or EXCSQLSTT, with the parameters behind it.
inline bool Session::execute(size_t& at, bool query) {
  const Object& o = chain[at - 1];
  auto p = query ? parameters(server, o.body, {0x2113, 0x2114, 0x215D, 0x214B}, "OPNQRY") : parameters(server, o.body, {0x2113, 0x2105, 0x2111, 0x2114, 0x2141, 0x2140, 0x2142}, "EXCSQLSTT");
  server.log.push_back(query ? "OPEN" : "EXECUTE");
  if (!prepared) {
    server.complain("nothing is prepared");
    return false;
  }
  const Answer& a = *prepared;
  const bool call = !a.results.empty() || !a.outputs.empty() || prepared_sql.substr(0, 4) == "CALL";
  if (query || call) server.expect(p[0x2114] == be(32767, 4), "the size of a block is wrong");
  server.expect(query == !a.columns.empty(), query ? "OPNQRY for a statement without rows" : "EXCSQLSTT for a query");
  if (query) server.expect(p.count(0x214B) == (server.sql_level >= 9 ? 1u : 0u), "DYNDTAFMT is not for this server");
  if (call) server.expect(p[0x2141] == be(0xFFFF, 2) && p[0x2140] == be(0xFFFF, 2) && p.count(0x2142), "a CALL without results");

  if (at < chain.size() && chain[at].cp == 0x2412) {   // SQLDTA
    auto d = parameters(server, chain[at].body, {0x0010, 0x147A}, "SQLDTA");
    ++at;
    const Bytes description = d[0x0010], values = d[0x147A];
    bool first = true;
    size_t i = 0;
    for (; i < description.size() && uint8_t(description[i + 1]) != 0x71; i += uint8_t(description[i])) {
      server.expect(description.substr(i + 1, 2) == (first ? hex("76 D0") : hex("7F 00")), "a group of parameters is wrong");
      first = false;
      for (size_t k = i + 3; k < i + uint8_t(description[i]); k += 3) server.sent.push_back({uint8_t(description[k]), uint16_t(read_be(description, k + 1, 2)), false, {}});
      if (uint8_t(description[i]) < 3) break;
    }
    server.expect(description.substr(i) == hex("06 71 E4 D0 00 01"), "the description of the parameters ends wrong");
    size_t v = 1;
    server.expect(!values.empty() && values[0] == 0, "there is no row of parameters");
    for (Sent& s : server.sent) {
      server.expect(s.type & 1, "a parameter cannot be NULL");
      const uint8_t indicator = uint8_t(values[v < values.size() ? v : 0]);
      ++v;
      s.null = indicator == 0xFF;
      server.expect(s.null || indicator == 0, "whether a parameter is NULL is not said right");
      if (s.null) continue;
      size_t n = 0;
      switch (s.type & 0xFE) {
        case 0x04: n = 2; break;
        case 0x02: n = 4; break;
        case 0x16: case 0x0A: n = 8; break;
        case 0xBE: n = 1; break;
        case 0x28: case 0x3E: case 0xC2: n = size_t(read_be(values, v, 2)); v += 2; break;
        case 0xC8: case 0xCE: case 0xC6:
          server.expect(s.length == 0x8009 && values[v] == 2, "the place of a large object is wrong");
          s.external = true;
          n = size_t(read_be(values, v + 1, 8));
          v += 9;
          break;
        default: server.complain("a parameter has the type " + std::to_string(s.type));
      }
      if (s.external) {
        s.length = 0, s.bytes = std::to_string(n);
        continue;
      }
      s.bytes = values.substr(std::min(v, values.size()), n);
      v += n;
    }
    server.expect(v == values.size(), "the parameters do not end where they should");
    for (Sent& s : server.sent) {
      if (!s.external) continue;
      if (at >= chain.size() || chain[at].cp != 0x146C) {
        server.complain("a large object did not come");
        break;
      }
      const Bytes object = chain[at++].body;
      server.expect(object[0] == 0 && object.size() == size_t(stoull(s.bytes)) + 1, "a large object has another size than was said");
      s.bytes = object.substr(1);
    }
  }
  in_work = true;
  if (server.repeats_types) data(o.number, 0x002F, server.name(server.types_name)), data(o.number, 0x0035, param(0x119C, be(server.single, 2)) + param(0x119D, be(server.graphic, 2)) + param(0x119E, be(server.mixed, 2)));
  if (a.waits) {
    waiting = true, waiting_number = o.number;
    return false;
  }
  if (!a.instead.empty()) {
    reply(o.number, uint16_t(read_be(a.instead, 0, 2)), a.instead.substr(2));
    if (a.rolled_back) reply(o.number, 0x220D, severity(8) + param(0x2115, Bytes(1, '\x02')));
    return false;
  }
  if (a.result.code < 0) {
    if (query) reply(o.number, 0x2212, severity(8) + param(0x2110, server.name(server.database)));
    data(o.number, 0x2408, server.ca(a.result));
    if (a.rolled_back) reply(o.number, 0x220D, severity(8) + param(0x2115, Bytes(1, '\x02')));
    return false;
  }
  const auto row_bytes = [&](const std::vector<Column>& columns, const std::vector<Value>& values, std::vector<Bytes>* objects, bool always) {
    Bytes row = hex("FF 00");
    for (size_t i = 0; i < columns.size(); ++i) {
      const Value& v = values[i];
      if (FakeDb2::may_be_null(columns[i])) row += v.null ? '\xFF' : '\0';
      if (v.null) continue;
      row += v.bytes;
      if (v.external) objects->push_back((FakeDb2::may_be_null(columns[i]) || always ? Bytes(1, '\0') : Bytes()) + v.object);
    }
    return row;
  };
  const auto open_query = [&](const Answer& r, const Bytes& package) {
    open.emplace_back();
    Open& q = open.back();
    q.answer = &r, q.number = o.number, q.package = package, q.instance = be(open.size(), 8);
    for (const auto& values : r.rows) {
      std::vector<Bytes> objects;
      q.rows += row_bytes(r.columns, values, &objects, false);
      for (const Bytes& b : objects) q.objects.push_back({q.rows.size(), b});
    }
    reply(o.number, 0x2205, severity(0) + param(0x2102, be(0x2417, 2)) + param(0x215B, q.instance));
    if (r.result.code) data(o.number, 0x2408, server.ca(r.result));
    if (call) data(o.number, 0x2411, server.da(Ca(), r.columns));
    data(o.number, 0x241A, FakeDb2::description(r.columns));
    q.waits = r.waits_later;
    write_rows(q, o.number, r.first_blocks);
  };
  if (query) {
    open_query(a, p[0x2113]);
    return true;
  }
  if (!call) {
    reply(o.number, 0x2218, severity(0));
    data(o.number, 0x2408, server.ca(a.result));
    return true;
  }
  std::vector<Bytes> packages;
  Bytes list, locators;
  for (size_t i = 0; i < a.results.size(); ++i) {
    Bytes package = p[0x2113];
    package.back() = char(40 + i);
    packages.push_back(package);
    list += param(0x2113, package);
    locators += server.number(i + 1, 4) + server.pair("C" + std::to_string(i)) + server.number(uint32_t(-1), 4);
  }
  if (!a.results.empty()) reply(o.number, 0x2219, severity(0) + param(0x2139, list));
  std::vector<Bytes> objects;
  if (a.outputs.empty()) data(o.number, 0x2408, server.ca(a.result));
  else data(o.number, 0x2413, param(0x0010, FakeDb2::description(a.outputs)) + param(0x147A, row_bytes(a.outputs, a.output, &objects, true)));
  if (!a.results.empty()) data(o.number, 0x240E, server.number(a.results.size(), 2) + locators);
  for (size_t i = 0; i < a.results.size(); ++i) open_query(a.results[i], packages[i]);
  for (const Bytes& b : objects) data(o.number, 0x146C, b);
  return true;
}
}  // namespace fakedb2
