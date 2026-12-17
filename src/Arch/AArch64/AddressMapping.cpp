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

#include "Arch/AddressMapping.hpp"

namespace arch {

// Has the CPU translate the address for a read, without reading. (Interrupts are off meanwhile: another thread's question would overwrite the answer.)
bool cpu_maps(uint64_t address) {
  uint64_t level, masks, result;
  __asm__ volatile("mrs %0, CurrentEL" : "=r"(level));
  __asm__ volatile("mrs %0, daif" : "=r"(masks));
  __asm__ volatile("msr daifset, #3" ::: "memory");
  if (((level >> 2) & 3) == 2) __asm__ volatile("at s1e2r, %0" :: "r"(address));
  else __asm__ volatile("at s1e1r, %0" :: "r"(address));
  __asm__ volatile("isb\n mrs %0, par_el1" : "=r"(result));
  __asm__ volatile("msr daif, %0" :: "r"(masks) : "memory");
  return !(result & 1);
}

}  // namespace arch
