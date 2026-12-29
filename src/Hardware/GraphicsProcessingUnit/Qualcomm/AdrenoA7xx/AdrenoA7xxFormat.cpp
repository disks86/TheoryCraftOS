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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxFormat.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxFormatTable.hpp"

namespace hardware::adreno_a7xx {

Optional<FormatCodes> find_format(StringView name) {
  for (const formats::FormatRow& row : formats::kFormatRows) {
    if (StringView(row.name).equals(name)) return FormatCodes{row.vertex, row.texture, row.color, row.swap};
  }
  return Optional<FormatCodes>();
}

}  // namespace hardware::adreno_a7xx
