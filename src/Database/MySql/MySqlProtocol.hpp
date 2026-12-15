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

// The pieces of the MySQL client/server protocol (protocol 10 with the 4.1 extensions, what MySQL and MariaDB speak). Everything travels in packets: a three
// byte length, a sequence number that counts up within one command, and the payload, numbers little endian. A payload of 16 MB - 1 bytes or more is cut
// into several packets. This file has the numbers of the protocol and the reader and writer for payloads; the packets themselves are MySqlConnection's.
#pragma once
#include "Database/DatabaseTypes.hpp"
#include "Utility/ByteBuffer.hpp"

namespace database::mysql {

constexpr uint32_t kMaxPacketPayload = 0xFFFFFF;

// What client and server can do (the capability flags of the handshake).
enum Capability : uint32_t {
  kClientLongPassword = 1u << 0,       // (MariaDB calls it CLIENT_MYSQL and leaves it out of its greeting)
  kClientLongFlag = 1u << 2,
  kClientConnectWithDb = 1u << 3,
  kClientProtocol41 = 1u << 9,
  kClientSsl = 1u << 11,
  kClientTransactions = 1u << 13,
  kClientSecureConnection = 1u << 15,
  kClientMultiStatements = 1u << 16,
  kClientMultiResults = 1u << 17,
  kClientPsMultiResults = 1u << 18,
  kClientPluginAuth = 1u << 19,
  kClientConnectAttributes = 1u << 20,
  kClientPluginAuthLenencData = 1u << 21,
  kClientDeprecateEof = 1u << 24,
};

// The status flags of OK and EOF packets.
constexpr uint32_t kStatusInTransaction = 0x0001, kStatusMoreResults = 0x0008, kStatusNoBackslashEscapes = 0x0200;

enum class Command : uint8_t { Quit = 0x01, InitDb = 0x02, Query = 0x03, Ping = 0x0E, StmtPrepare = 0x16, StmtExecute = 0x17, StmtClose = 0x19 };

// The types of columns and parameters.
enum class FieldType : uint8_t {
  Decimal = 0, Tiny = 1, Short = 2, Long = 3, Float = 4, Double = 5, Null = 6, Timestamp = 7, LongLong = 8, Int24 = 9, Date = 10, Time = 11, DateTime = 12, Year = 13,
  NewDate = 14, VarChar = 15, Bit = 16, Vector = 242, Json = 245, NewDecimal = 246, Enum = 247, Set = 248, TinyBlob = 249, MediumBlob = 250, LongBlob = 251,
  Blob = 252, VarString = 253, String = 254, Geometry = 255,
};
constexpr uint32_t kColumnUnsigned = 32, kColumnZerofill = 64;
constexpr uint32_t kBinaryCharset = 63;

// Error numbers the driver looks at.
constexpr uint32_t kErrEmptyQuery = 1065, kErrQueryInterrupted = 1317;

// Builds a payload in a ByteBuffer. Any failure (memory) is remembered: ok() says whether all of it fitted.
class PayloadWriter {
 public:
  explicit PayloadWriter(ByteBuffer& out) : out_(out) {}
  [[nodiscard]] bool ok() const { return ok_; }

  void put8(uint32_t v) { ok_ = out_.put8(static_cast<uint8_t>(v)) && ok_; }
  void put16(uint32_t v) { ok_ = out_.put16(v) && ok_; }
  void put32(uint32_t v) { ok_ = out_.put32(v) && ok_; }
  void put64(uint64_t v) {
    put32(static_cast<uint32_t>(v));
    put32(static_cast<uint32_t>(v >> 32));
  }
  void put_zeros(uint64_t count) { ok_ = out_.put_zeros(count) && ok_; }
  void put_bytes(ConstByteView v) { ok_ = out_.append(v) && ok_; }
  // Text followed by a zero byte.
  void put_cstring(StringView text) {
    put_bytes(text.bytes());
    put8(0);
  }
  // A "length-encoded" number: one byte up to 250, else a marker and 2, 3 or 8 bytes.
  void put_lenenc(uint64_t v) {
    if (v < 251) return put8(static_cast<uint32_t>(v));
    if (v < 0x10000) {
      put8(0xFC);
      return put16(static_cast<uint32_t>(v));
    }
    if (v < 0x1000000) {
      put8(0xFD);
      put16(static_cast<uint32_t>(v & 0xFFFF));
      return put8(static_cast<uint32_t>(v >> 16));
    }
    put8(0xFE);
    put64(v);
  }
  void put_lenenc_bytes(ConstByteView v) {
    put_lenenc(v.size());
    put_bytes(v);
  }

 private:
  ByteBuffer& out_;
  bool ok_ = true;
};

// Reads the fields of one payload. A read past the end makes ok() false and gives zeros.
class PayloadReader {
 public:
  explicit PayloadReader(ConstByteView body) : data_(body) {}
  [[nodiscard]] bool ok() const { return ok_; }
  bool at_end() const { return pos_ >= data_.size(); }
  uint64_t remaining() const { return data_.size() - pos_; }

  uint8_t get8() { return static_cast<uint8_t>(read(1)); }
  uint32_t get16() { return static_cast<uint32_t>(read(2)); }
  uint32_t get32() { return static_cast<uint32_t>(read(4)); }
  uint64_t get64() { return read(8); }
  // A length-encoded number. 0xFB (NULL in a text row) and 0xFF are not numbers: ok() becomes false.
  uint64_t get_lenenc() {
    const uint8_t first = get8();
    if (first < 251) return first;
    if (first == 0xFC) return read(2);
    if (first == 0xFD) return read(3);
    if (first == 0xFE) return read(8);
    fail();
    return 0;
  }
  // The next `count` bytes (a view into the body).
  ConstByteView get_bytes(uint64_t count) {
    if (count > remaining()) [[unlikely]] {
      fail();
      return ConstByteView();
    }
    const ConstByteView v = data_.subview(pos_, count);
    pos_ += count;
    return v;
  }
  ConstByteView get_lenenc_bytes() { return get_bytes(get_lenenc()); }
  // Text up to a zero byte (which is consumed).
  StringView get_cstring() {
    const uint64_t end = StringView(data_).find('\0', pos_);
    if (end == StringView::npos) [[unlikely]] {
      fail();
      return StringView();
    }
    const StringView v(data_.subview(pos_, end - pos_));
    pos_ = end + 1;
    return v;
  }
  // The next cell of a text row is NULL (and is consumed then).
  bool take_null() {
    uint8_t b = 0;
    if (!data_.try_get(pos_, &b) || b != 0xFB) return false;
    ++pos_;
    return true;
  }
  ConstByteView rest() const { return data_.subview(pos_); }

 private:
  void fail() {
    ok_ = false;
    pos_ = data_.size();
  }
  uint64_t read(uint32_t bytes) {
    if (remaining() < bytes) [[unlikely]] {
      fail();
      return 0;
    }
    uint64_t v = 0;
    for (uint32_t i = 0; i < bytes; ++i) v |= uint64_t{data_[pos_ + i]} << (8 * i);
    pos_ += bytes;
    return v;
  }
  ConstByteView data_;
  uint64_t pos_ = 0;
  bool ok_ = true;
};

}  // namespace database::mysql
