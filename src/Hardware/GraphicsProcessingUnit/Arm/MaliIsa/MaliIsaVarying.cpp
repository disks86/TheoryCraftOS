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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaVarying.hpp"

namespace hardware::mali_isa::varying {

namespace {

uint32_t next_power_of_two(uint32_t v) {
  uint32_t p = 1;
  while (p < v) p <<= 1;
  return p;
}

}  // namespace

Optional<uint32_t> pack_varyings(ArrayView<VaryingSlot> slots) {
  uint32_t end = 0;
  for (VaryingSlot& s : slots) {
    if (s.components < 1 || s.components > 4 || s.type > VaryingType::I16) [[unlikely]] return {};
    const uint32_t size = s.components * type_bytes(s.type);   // at most 16
    const uint32_t align = next_power_of_two(size);
    const uint32_t offset = (end + align - 1) & ~(align - 1);
    if (offset >= kMaxVaryingBytes || size > kMaxVaryingBytes - offset) [[unlikely]] return {};
    s.offset = offset;
    end = offset + size;
  }
  if (end >= kMaxVaryingBytes) [[unlikely]] return {};
  return end;
}

}  // namespace hardware::mali_isa::varying
