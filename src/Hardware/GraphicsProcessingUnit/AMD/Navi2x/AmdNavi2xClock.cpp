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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xClock.hpp"

namespace hardware::amd_navi2x {

bool read_gpu_clock(amd_core::AmdCoreMmio& mmio, const Navi2xIdentity& id, uint64_t* ticks) {
  if ((id.clock_upper_word == 0 && id.clock_lower_word == 0) || id.clock_upper_word == id.clock_lower_word) [[unlikely]] return false;
  const uint32_t upper = mmio.read(id.clock_upper_word);
  uint32_t lower = mmio.read(id.clock_lower_word);
  const uint32_t again = mmio.read(id.clock_upper_word);
  if (again != upper) lower = mmio.read(id.clock_lower_word);
  if (again == 0xFFFFFFFFu && lower == 0xFFFFFFFFu) [[unlikely]] return false;
  *ticks = uint64_t{again} << 32 | lower;
  return true;
}

}  // namespace hardware::amd_navi2x
