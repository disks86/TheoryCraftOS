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

// DER (X.690) as Kerberos (RFC 4120 section 5), GSS-API (RFC 2743 3.1) and SPNEGO (RFC 4178) use it: a writer that nests constructed
// values and fixes their lengths when they are closed (in the shortest form, as DER requires), and a bounds-checked reader of single-byte
// tags with definite lengths. Every value read is a view into the input.
//
//   DerWriter w(buffer);
//   const uint64_t seq = w.begin(der::kSequence);
//   w.explicit_integer(0, 5);
//   w.end(seq);
//   if (!w.ok()) ...
#pragma once
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/StringView.hpp"

namespace network::kerberos {

namespace der {
constexpr uint8_t kBoolean = 0x01, kInteger = 0x02, kBitString = 0x03, kOctetString = 0x04, kOid = 0x06, kEnumerated = 0x0A,
                  kGeneralizedTime = 0x18, kGeneralString = 0x1B, kSequence = 0x30;
constexpr uint8_t context(uint8_t n) { return static_cast<uint8_t>(0xA0 | n); }       // [n] EXPLICIT (constructed)
constexpr uint8_t application(uint8_t n) { return static_cast<uint8_t>(0x60 | n); }   // [APPLICATION n] (constructed)
}  // namespace der

class DerWriter {
 public:
  explicit DerWriter(ByteBuffer& out) : out_(out) {}
  bool ok() const { return ok_; }

  // Opens a constructed value with `tag`; returns the mark end() takes.
  uint64_t begin(uint8_t tag);
  // Closes the value begin() opened, writing its length in the shortest form.
  void end(uint64_t mark);
  // [n] EXPLICIT around what follows, closed by end().
  uint64_t begin_explicit(uint8_t n) { return begin(der::context(n)); }

  void tlv(uint8_t tag, ConstByteView content);
  void raw(ConstByteView encoded);   // an already encoded value
  void integer(int64_t value);
  void boolean(bool value);
  void octets(ConstByteView value) { tlv(der::kOctetString, value); }
  void general_string(StringView value) { tlv(der::kGeneralString, value.bytes()); }
  // KerberosTime: GeneralizedTime "YYYYMMDDHHMMSSZ" of seconds since 1970 (UTC).
  void time(uint64_t unix_seconds);
  // KerberosFlags: a BIT STRING of 32 bits, bit 0 the most significant of `flags`.
  void flags32(uint32_t flags);

  // [n] { value }.
  void explicit_integer(uint8_t n, int64_t value);
  void explicit_octets(uint8_t n, ConstByteView value);
  void explicit_string(uint8_t n, StringView value);
  void explicit_time(uint8_t n, uint64_t unix_seconds);
  void explicit_flags(uint8_t n, uint32_t flags);
  void explicit_raw(uint8_t n, ConstByteView encoded);

 private:
  static constexpr uint64_t kLengthRoom = 5;   // the longest length this writer produces: 0x84 and four bytes
  ByteBuffer& out_;
  bool ok_ = true;
};

class DerReader {
 public:
  DerReader() = default;
  explicit DerReader(ConstByteView data) : in_(data) {}
  bool at_end() const { return in_.at_end(); }
  bool ok() const { return ok_; }
  // The tag of the next value (0 at the end).
  uint8_t peek() const;
  // The next value's tag, contents and whole encoding. False (the reader failed) if there is none or it runs past the end.
  [[nodiscard]] bool next(uint8_t* tag, ConstByteView* content, ConstByteView* encoded = nullptr);
  // The next value, which must have `tag`.
  [[nodiscard]] bool expect(uint8_t tag, ConstByteView* content, ConstByteView* encoded = nullptr);
  // The next value is a constructed one with `tag`: a reader over its contents.
  [[nodiscard]] bool enter(uint8_t tag, DerReader* inner, ConstByteView* encoded = nullptr);
  // [n] EXPLICIT: a reader over what it holds.
  [[nodiscard]] bool explicit_(uint8_t n, DerReader* inner) { return enter(der::context(n), inner); }
  // The same when [n] is next; *present false (and nothing read) when another tag is.
  [[nodiscard]] bool optional_explicit(uint8_t n, DerReader* inner, bool* present);

  // Primitive values.
  [[nodiscard]] bool integer(int64_t* value);
  [[nodiscard]] bool boolean(bool* value);
  [[nodiscard]] bool octets(ConstByteView* value) { return expect(der::kOctetString, value); }
  // A GeneralString (or the other string types KDCs have been seen to send: IA5String, UTF8String, PrintableString).
  [[nodiscard]] bool string(StringView* value);
  [[nodiscard]] bool time(uint64_t* unix_seconds);
  [[nodiscard]] bool flags32(uint32_t* flags);

  // [n] { value } with nothing after the value inside.
  [[nodiscard]] bool explicit_integer(uint8_t n, int64_t* value);
  [[nodiscard]] bool explicit_octets(uint8_t n, ConstByteView* value);
  [[nodiscard]] bool explicit_string(uint8_t n, StringView* value);
  [[nodiscard]] bool explicit_time(uint8_t n, uint64_t* unix_seconds);
  [[nodiscard]] bool explicit_flags(uint8_t n, uint32_t* flags);
  // [n] holding one value of any kind: that value's whole encoding.
  [[nodiscard]] bool explicit_raw(uint8_t n, ConstByteView* encoded);
  // Skips [n] if it is next (an optional field this code does not use).
  [[nodiscard]] bool skip_optional(uint8_t n);

  bool fail() {
    ok_ = false;
    return false;
  }

 private:
  ByteReader in_;
  bool ok_ = true;
};

// Civil time: seconds since 1970-01-01T00:00:00Z from a date and time, and back (proleptic Gregorian). False for a date out of range.
[[nodiscard]] bool unix_from_civil(uint32_t year, uint32_t month, uint32_t day, uint32_t hour, uint32_t minute, uint32_t second, uint64_t* out);
void civil_from_unix(uint64_t unix_seconds, uint32_t* year, uint32_t* month, uint32_t* day, uint32_t* hour, uint32_t* minute, uint32_t* second);

}  // namespace network::kerberos
