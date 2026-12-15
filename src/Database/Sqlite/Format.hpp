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

// printf() as SQLite has it, for the SQL functions printf() and format() and for the numbers the engine shows.
#pragma once
#include <stdint.h>
#include "Utility/String.hpp"

namespace database::sqlite {

// One "%..." of a format.
struct FormatSpec {
  char type = 0;               // d, f, e, E, g, G, x, X, o, u, c, s, q, Q, w, ...
  int32_t width = 0;
  int32_t precision = -1;      // -1: none given
  bool left = false;           // '-'
  char sign = 0;               // '+' or ' '
  bool alternate = false;      // '#'
  bool more_digits = false;    // '!'
  bool zero_pad = false;       // '0'
  bool thousands = false;      // ','
};

[[nodiscard]] bool append_formatted_real(String* out, double r, const FormatSpec& spec);
[[nodiscard]] bool append_formatted_integer(String* out, int64_t value, const FormatSpec& spec);
// %s, %q (quotes doubled), %Q (also put in quotes) and %w ("" doubled). `null` for an SQL NULL.
[[nodiscard]] bool append_formatted_text(String* out, StringView text, bool null, const FormatSpec& spec);

}  // namespace database::sqlite
