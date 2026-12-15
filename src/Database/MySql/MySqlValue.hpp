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

// The values of MySQL columns: which DbType a column has, and its values as text. The binary protocol (statements with parameters) sends numbers and dates as
// numbers; they are written here exactly as the server writes them in the text protocol, so that a program sees no difference.
#pragma once
#include "Database/MySql/MySqlProtocol.hpp"

namespace database::mysql {

// What a column definition says about the values.
struct ColumnFormat {
  FieldType type = FieldType::Null;
  uint32_t charset = 0;
  uint32_t length = 0;     // the width it is shown with (bits, for BIT)
  uint32_t flags = 0;
  uint32_t decimals = 0;   // digits after the point; more than 30: as many as the value needs
};

// The kind of value a program sees. Text in the "binary" character set is Bytes; BIT(1) is a Boolean and wider bit fields are integers; TINYINT(1) stays an
// Integer (it holds -128 to 127).
DbType db_type_for(const ColumnFormat& column);

// The value of one cell of a text row: `raw` as it is for nearly all types, \x and hex digits for Bytes (what TextResultSet::get_bytes() reads), a decimal
// number for BIT. `scratch` holds the text where it is not `raw` itself; `*out` points into one of the two. False when memory ran out.
[[nodiscard]] bool text_value(const ColumnFormat& column, ConstByteView raw, String* scratch, StringView* out);

enum class ValueStatus : uint8_t { Ok, Malformed, OutOfMemory };
// Reads the next value of a binary row and gives its text, like text_value().
[[nodiscard]] ValueStatus binary_value(const ColumnFormat& column, PayloadReader* in, String* scratch, StringView* out);

// A floating point number the way MySQL writes it. append_real: the shortest digits that read back as the same DOUBLE (at most six for a FLOAT, as the server
// does), in the form 1.5e20 when the point is more than 15 places away. append_fixed: rounded to `decimals` places (DOUBLE(10,2)).
[[nodiscard]] bool append_real(String* out, double value, bool single);
[[nodiscard]] bool append_fixed(String* out, double value, uint32_t decimals);

}  // namespace database::mysql
