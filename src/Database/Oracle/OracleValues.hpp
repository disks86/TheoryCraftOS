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
// The values of Oracle's types as it sends them, and the text they become:
//
//   NUMBER, FLOAT               42, -0.5, 1.5E+60 (as it is up to 40 digits before or behind the point), Infinity
//   BINARY_FLOAT, BINARY_DOUBLE the shortest number that reads back as the value; NaN, Infinity
//   DATE                        2024-02-29 23:59:59 (it always has a time)
//   TIMESTAMP(n)                2024-02-29 23:59:59.123456 (n digits)
//   TIMESTAMP WITH TIME ZONE    2024-02-29 23:59:59.123456 +02:00 (the local time of the offset). A value in a named region comes with its moment in UTC and the region's
//                               number, whose name only Oracle's own files know: it is shown in UTC, +00:00
//   ... WITH LOCAL TIME ZONE    the same in the time zone of the session, which the driver sets to UTC
//   INTERVAL DAY TO SECOND      5 10:20:30.5, -1 00:00:00 (what TO_DSINTERVAL takes)
//   INTERVAL YEAR TO MONTH      2-03, -0-01
//   RAW, BLOB, BFILE            \x and hexadecimal digits, the form IResultSet::get_bytes() reads
//   ROWID                       AAAR3sAAEAAAACXAAA
#pragma once
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"

namespace database::oracle {

enum class Decoded : uint8_t { Ok, Malformed, OutOfMemory };
constexpr Decoded decoded(bool fitted) { return fitted ? Decoded::Ok : Decoded::OutOfMemory; }

[[nodiscard]] Decoded append_number(String* out, ConstByteView raw);
// `digits` of the fraction of a second, or kAsNeeded: those there are.
constexpr int32_t kAsNeeded = -1;
// 7 bytes (DATE), 11 (with a fraction) or 13 (with a time zone). `local`: it is in the session's time zone, UTC.
[[nodiscard]] Decoded append_date(String* out, ConstByteView raw, bool with_fraction, int32_t digits, bool local);
[[nodiscard]] Decoded append_interval_days(String* out, ConstByteView raw, int32_t digits);
[[nodiscard]] Decoded append_interval_years(String* out, ConstByteView raw);
// The bits of a BINARY_FLOAT (4 bytes) or BINARY_DOUBLE (8), which are stored so that they sort as bytes.
[[nodiscard]] bool read_binary_float(ConstByteView raw, uint64_t* bits);
[[nodiscard]] Decoded append_binary_float(String* out, ConstByteView raw);
[[nodiscard]] bool append_hex(String* out, ConstByteView raw);   // (without \x)
struct Rowid {
  uint32_t object = 0, block = 0;
  uint32_t file = 0, slot = 0;
  bool empty() const { return (object | block | file | slot) == 0; }
};
[[nodiscard]] bool append_rowid(String* out, const Rowid& rowid);
// A "universal" rowid: 1 and an ordinary one, or the key of a row in an index-organized table, which is shown as '*' and base64.
[[nodiscard]] Decoded append_universal_rowid(String* out, ConstByteView raw);

// Values to send.
constexpr uint32_t kMaxNumber = 22;
[[nodiscard]] bool append_oracle_number(ByteBuffer* out, int64_t v);   // as Oracle stores it, without a length
[[nodiscard]] bool append_oracle_double(ByteBuffer* out, double v);

// Text. `set` is Oracle's number for a character set; what is not valid in it becomes U+FFFD.
[[nodiscard]] bool append_text(String* out, uint16_t set, ConstByteView raw);
[[nodiscard]] bool append_utf8_from_utf16be(String* out, ConstByteView raw);
[[nodiscard]] bool append_utf8_from_utf16le(String* out, ConstByteView raw);
[[nodiscard]] bool append_utf16be(ByteBuffer* out, StringView text);   // false for malformed UTF-8 too

}  // namespace database::oracle
