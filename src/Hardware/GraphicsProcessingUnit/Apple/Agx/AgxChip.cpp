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

#include "AgxChip.hpp"

namespace hardware::agx {

bool chip_for_compatible(StringView compatible, Soc* out) {
  for (const ChipInfo& chip : kChips) {
    if (compatible.equals(StringView(chip.mainline_compatible)) || compatible.equals(StringView(chip.asahi_compatible))) {
      *out = chip.soc;
      return true;
    }
  }
  return false;
}

bool chip_for_compatibles(const StringView* compatibles, uint32_t count, Soc* out) {
  for (uint32_t i = 0; i < count; ++i) {
    if (chip_for_compatible(compatibles[i], out)) return true;
  }
  return false;
}

bool product_name(uint32_t generation, char variant, uint32_t revision_code, FixedString<64>* out) {
  out->clear();
  if (generation < 13 || generation > 99) [[unlikely]] return false;
  const char* suffix = variant == 'S' ? " Pro" : variant == 'C' ? " Max" : variant == 'D' ? " Ultra" : "";
  constexpr char kHex[] = "0123456789ABCDEF";
  const uint32_t printed = (revision_code + 0xA0) & 0xFF;
  const char revision[2] = {kHex[printed >> 4], kHex[printed & 0xF]};
  bool ok = out->append("Apple M") && out->append_uint(generation - 12) && out->append(suffix) && out->append(" (G") && out->append_uint(generation) &&
            out->push_back(variant) && out->push_back(' ') && out->append(StringView(revision, 2)) && out->push_back(')');
  if (!ok) [[unlikely]] out->clear();
  return ok;
}

}  // namespace hardware::agx
