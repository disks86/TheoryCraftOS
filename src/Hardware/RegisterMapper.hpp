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

#pragma once
#include <stdint.h>
#include "Hardware/Mmio.hpp"

namespace hardware {

// Gets a device's registers (or any range of physical addresses that is not memory the OS owns) mapped for the CPU: MmioMapper does it on the real machine, a test
// hands out plain memory. A range that overlaps memory the OS uses is refused, so asking is also how a driver finds out it must not touch a range.
class IRegisterMapper {
 public:
  virtual bool map_registers(uint64_t physical, uint64_t length, MmioRegion* region) = 0;
  // Makes the CPU combine its writes to a screen's memory [physical, physical + length), mapped 1:1 already: each one by itself is slow. False if it
  // stays as it was mapped, which only costs time.
  virtual bool combine_writes(uint64_t physical, uint64_t length) { (void)physical; (void)length; return false; }
  // Maps [physical, physical + length) uncached even where the firmware already mapped it cached: for memory a device reads behind the CPU's caches
  // (an APU's video-memory carve-out, which UEFI maps write-back). map_registers() keeps such a mapping, and the device would read stale memory.
  // False where that cannot be done; the default refuses.
  virtual bool map_uncached(uint64_t physical, uint64_t length, MmioRegion* region) { (void)physical; (void)length; (void)region; return false; }
  // Maps [physical, physical + length) write-back: device memory the CPU caches and the driver keeps coherent by writing its lines back and
  // dropping them around the device's use (an APU's carve-out holding images both draw into). False where that cannot be done; the default refuses.
  virtual bool map_cached(uint64_t physical, uint64_t length, MmioRegion* region) { (void)physical; (void)length; (void)region; return false; }

 protected:
  constexpr IRegisterMapper() = default;
  ~IRegisterMapper() = default;
};

}  // namespace hardware
