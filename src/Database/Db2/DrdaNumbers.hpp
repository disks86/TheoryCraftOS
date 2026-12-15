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

// The numbers of Db2 that no processor of ours has, as text: packed and zoned decimals, decimal floating point, and the floating point of System/370; and
// binary floating point in as few digits as will do.
#pragma once
#include "Database/FloatText.hpp"
#include "Utility/String.hpp"

namespace database::db2 {

enum class ValueText : uint8_t { Ok, Malformed, OutOfMemory };

// Packed decimal: two digits to a byte, and the sign in the last half byte. "-12.50" with a scale of 2.
[[nodiscard]] ValueText append_packed(String* out, ConstByteView packed, uint32_t scale);
// Zoned decimal: a digit to a byte, in EBCDIC or ASCII, the sign in the first half of the last byte.
[[nodiscard]] ValueText append_zoned(String* out, ConstByteView zoned, uint32_t scale);
// DECFLOAT(16) and DECFLOAT(34), of 8 and 16 bytes, big endian, in the packed form of IEEE 754 ("densely packed decimal"). The digits are kept as they are: 1.50 is
// not 1.5. With an exponent where the standard has one (1.5E+10, 1E-9).
[[nodiscard]] ValueText append_decfloat(String* out, ConstByteView value);

// The bits of the IEEE double for a System/370 floating point number of 4 or 8 bytes, given as one number (of 4: in the upper half).
uint64_t double_from_hex_float(uint64_t bits);
// Those of an IEEE number of 128 bits.
uint64_t double_from_quad(uint64_t high, uint64_t low);

}  // namespace database::db2
