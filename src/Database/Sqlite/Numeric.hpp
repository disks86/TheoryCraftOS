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

// How SQLite reads and writes numbers. The results are the same, digit for digit, as those of SQLite itself on a PC, which works with 80-bit numbers here: so does
// this, with whole-number arithmetic that runs anywhere.
#pragma once
#include <stdint.h>
#include "Utility/String.hpp"

namespace database::sqlite {

// What read_real() found.
enum class NumberText : int8_t {
  Prefix = -1,    // a number with a '.' or an exponent, and then something else
  None = 0,       // no number, or a whole number and then something else (*out is the number at the start, or 0)
  Integer = 1,    // digits only
  Real = 2,       // with a '.' or an exponent
  RealExponent = 3,   // with both
};
NumberText read_real(StringView text, double* out);

enum class IntegerText : int8_t {
  None = -1,      // no digits
  Whole = 0,
  Prefix = 1,     // digits and then something else
  TooBig = 2,     // *out is the nearest number there is
  Limit = 3,      // 9223372036854775808 exactly, which is a number only with a '-' in front
};
IntegerText read_integer(StringView text, int64_t* out);

// The whole number closest to zero from `r`; numbers too big give the largest there is.
int64_t real_to_integer(double r);
// Whether `r` is exactly the whole number `i`, and small enough that nothing is lost either way.
bool real_is_integer(double r, int64_t i);
// <0, 0, >0: compares exactly, without rounding the integer.
int compare_integer_real(int64_t i, double r);

// A number taken apart in decimal digits: 0.DDDD * 10^point.
struct Decimal {
  char digits[26];
  int32_t count = 0;
  int32_t point = 0;
  bool negative = false;
  bool infinite = false;
  bool nan = false;
};
// `round` > 0: so many significant digits; <= 0: so many digits behind the point (negated). Never more than `most` digits.
void decompose(double r, int32_t round, int32_t most, Decimal* out);

// The text of a real number as SQLite shows it: 15 digits, always with a point or an exponent ("1.0", "1.0e+20", "Inf").
[[nodiscard]] bool append_real(String* out, double r);

inline uint64_t real_bits(double r) { return __builtin_bit_cast(uint64_t, r); }
inline double bits_real(uint64_t b) { return __builtin_bit_cast(double, b); }
inline bool is_nan(double r) { return r != r; }
inline bool is_infinite(double r) { return (real_bits(r) & 0x7FFFFFFFFFFFFFFFull) == 0x7FF0000000000000ull; }

}  // namespace database::sqlite
