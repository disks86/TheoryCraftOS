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

// The rows of constant buffer 0 a TGSI text declares: what of a draw's constants the hardware devices send (virgl) or write (Venus) for it.
#pragma once
#include <stdint.h>

namespace graphics {

// One past the last row of constant buffer 0 a TGSI text declares (DCL CONST[a..b], DCL CONST[a], DCL CONST[0][a..b]; other buffers' declarations are not counted):
// what a stage given these constants reads of them. 0 when it declares none; ~0u when the text is not there (all of them).
inline uint32_t declared_constant_rows(const char* tgsi) {
  if (!tgsi) return ~0u;
  uint32_t rows = 0;
  const char* p = tgsi;
  auto number = [&](uint32_t* out) {
    if (*p < '0' || *p > '9') return false;
    uint64_t v = 0;
    while (*p >= '0' && *p <= '9' && v < 0xFFFFFFFFu) v = v * 10 + static_cast<uint32_t>(*p++ - '0');
    *out = static_cast<uint32_t>(v);
    return true;
  };
  static constexpr char kDecl[] = "DCL CONST[";
  for (; *p; ++p) {
    const char* q = p;
    uint32_t i = 0;
    while (kDecl[i] && q[i] == kDecl[i]) ++i;
    if (kDecl[i]) continue;
    p = q + i;
    uint32_t first = 0, last = 0;
    if (!number(&first)) return ~0u;
    if (*p == ']' && p[1] == '[') {      // (two dimensions: the buffer, then the rows)
      if (first != 0) continue;
      p += 2;
      if (!number(&first)) return ~0u;
    }
    last = first;
    if (p[0] == '.' && p[1] == '.') {
      p += 2;
      if (!number(&last)) return ~0u;
    }
    if (*p != ']' || last < first) return ~0u;
    if (last + 1 > rows) rows = last + 1;
  }
  return rows;
}

}  // namespace graphics
