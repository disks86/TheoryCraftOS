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

// Where a mark sits on its letter. Most fonts draw Hebrew points and accents about their origin, so that whoever sets the text has to put them in their
// place; Arabic marks are drawn at their height, and only the side matters.
#pragma once
#include <stdint.h>
#include "Font/BidiClass.hpp"

namespace font {

enum class MarkPlace : uint8_t { None, Centre, Right, Left, Above, Below };

constexpr MarkPlace hebrew_mark_place(uint32_t cp) {
  if (cp < 0x0591 || cp > 0x05C7 || bidi::class_of(cp) != bidi::Class::NSM) return cp == 0xFB1E ? MarkPlace::Above : MarkPlace::None;
  if (cp == 0x05BC) return MarkPlace::Centre;                     // dagesh, inside the letter
  if (cp == 0x05C1) return MarkPlace::Right;                      // shin dot
  if (cp == 0x05C2 || cp == 0x05B9 || cp == 0x05BA) return MarkPlace::Left;   // sin dot, holam
  const bool accent_below = cp == 0x0591 || cp == 0x0596 || cp == 0x059A || cp == 0x059B || (cp >= 0x05A2 && cp <= 0x05A7) || cp == 0x05AA || cp == 0x05AD;
  const bool point_below = (cp >= 0x05B0 && cp <= 0x05B8) || cp == 0x05BB || cp == 0x05BD || cp == 0x05C5 || cp == 0x05C7;
  return accent_below || point_below ? MarkPlace::Below : MarkPlace::Above;
}

// Above or Below for a mark of the Arabic script, None for anything else.
constexpr MarkPlace arabic_mark_place(uint32_t cp) {
  const bool arabic = (cp >= 0x0610 && cp <= 0x061A) || (cp >= 0x064B && cp <= 0x065F) || cp == 0x0670 || (cp >= 0x06D6 && cp <= 0x06ED) || (cp >= 0x0897 && cp <= 0x08FF);
  if (!arabic || bidi::class_of(cp) != bidi::Class::NSM) return MarkPlace::None;
  const bool below = cp == 0x061A || cp == 0x064D || cp == 0x0650 || cp == 0x0655 || cp == 0x0656 || cp == 0x065C || cp == 0x065F || cp == 0x06E3 || cp == 0x06EA || cp == 0x06ED ||
                     (cp >= 0x0899 && cp <= 0x089B) || (cp >= 0x08CF && cp <= 0x08D3) || cp == 0x08E3 || cp == 0x08E6 || cp == 0x08E9 || (cp >= 0x08ED && cp <= 0x08EF) ||
                     cp == 0x08F2 || cp == 0x08F6 || cp == 0x08F9 || cp == 0x08FA;
  return below ? MarkPlace::Below : MarkPlace::Above;
}

}  // namespace font
