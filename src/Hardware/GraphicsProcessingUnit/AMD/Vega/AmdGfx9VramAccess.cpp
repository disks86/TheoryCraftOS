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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9VramAccess.hpp"

namespace hardware::amd_gfx9 {

bool AmdGfx9VramAccess::read32(uint64_t offset, uint32_t* value) {
  if (!inside(offset, 4)) [[unlikely]] return false;
  if (offset < aperture_bytes_ && aperture_bytes_ - offset >= 4) {
    *value = aperture_->read32(offset);
    return true;
  }
  return mmio_.vram_read32(offset, value);
}

bool AmdGfx9VramAccess::write32(uint64_t offset, uint32_t value) {
  if (!inside(offset, 4)) [[unlikely]] return false;
  if (offset < aperture_bytes_ && aperture_bytes_ - offset >= 4) {
    aperture_->write32(offset, value);
    return true;
  }
  return mmio_.vram_write32(offset, value);
}

bool AmdGfx9VramAccess::read64(uint64_t offset, uint64_t* value) {
  if ((offset & 7) != 0 || !inside(offset, 8)) [[unlikely]] return false;
  uint32_t low = 0, high = 0;
  if (!read32(offset, &low) || !read32(offset + 4, &high)) [[unlikely]] return false;
  *value = uint64_t{high} << 32 | low;
  return true;
}

bool AmdGfx9VramAccess::write64(uint64_t offset, uint64_t value) {
  if ((offset & 7) != 0 || !inside(offset, 8)) [[unlikely]] return false;
  const uint32_t low = static_cast<uint32_t>(value), high = static_cast<uint32_t>(value >> 32);
  // VALID is bit 0 of the low word: an entry that becomes valid gets its high half first, one that becomes invalid loses VALID first.
  if (value & 1) return write32(offset + 4, high) && write32(offset, low);
  return write32(offset, low) && write32(offset + 4, high);
}

bool AmdGfx9VramAccess::fill32(uint64_t offset, uint64_t bytes, uint32_t value) {
  if ((bytes & 3) != 0 || !inside(offset, bytes)) [[unlikely]] return false;
  for (uint64_t at = 0; at < bytes; at += 4) {
    if (!write32(offset + at, value)) [[unlikely]] return false;
  }
  return true;
}

}  // namespace hardware::amd_gfx9
