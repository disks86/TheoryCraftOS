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

// Video memory as the CPU sees it (docs/Hardware/AMD/SouthernSeaIslands.md section 4: BAR 0 is "a CPU window onto the start of video
// memory"), and an allocator for the buffers the driver keeps there itself: the context-0 GART table and the per-process page directories
// and tables of section 9 ("page tables live in video memory"), the dummy and scratch pages of 7.4 / 7.5.
//
// Addresses are MC addresses (the GPU's physical address space of 9.1): the window's first byte is the first byte of video memory,
// whose MC address the firmware left in MC_VM_FB_LOCATION (7.4). Only the part of video memory the window shows can be allocated.
//
// Thread-safe: the allocator and fill32 take one lock (never held across a wait); the other accessors are single aligned accesses of the
// window and take none (two writers of the same word are the callers' business).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::amd_si {

class AmdSiVram {
 public:
  // `window`: the mapped CPU window onto video memory from its first byte; `mc_start`: the MC address of that byte; `vram_bytes`: the size of
  // video memory (CONFIG_MEMSIZE). The allocatable part is the smaller of the window and video memory.
  AmdSiVram(driver::IRegisterSpace& window, uint64_t mc_start, uint64_t vram_bytes)
      : window_(window), mc_start_(mc_start), vram_bytes_(vram_bytes) {}
  AmdSiVram(const AmdSiVram&) = delete;
  AmdSiVram& operator=(const AmdSiVram&) = delete;

  // Everything free except the first `reserved_low` bytes (what the firmware still scans out of, and its own reservations). False when the
  // window is empty or nothing is left.
  [[nodiscard]] bool reset(uint64_t reserved_low);
  // Takes [mc_address, mc_address + bytes) out of the allocator (a block the firmware owns). False unless all of it is free.
  [[nodiscard]] bool reserve(uint64_t mc_address, uint64_t bytes);
  // `bytes` at an `alignment` (a power of two of at least 4), filled with zeros. Empty when nothing fits (an ordinary outcome).
  [[nodiscard]] Optional<uint64_t> allocate(uint64_t bytes, uint64_t alignment);
  // Gives back an allocation by its first byte; false when none starts there.
  [[nodiscard]] bool release(uint64_t mc_address);

  // Whether [mc_address, mc_address + bytes) lies inside the window (no wrap-around).
  [[nodiscard]] bool visible(uint64_t mc_address, uint64_t bytes) const;
  // Little-endian accesses through the window; false (nothing touched) outside it or unaligned to the access size.
  [[nodiscard]] bool write32(uint64_t mc_address, uint32_t value);
  [[nodiscard]] bool read32(uint64_t mc_address, uint32_t* value);
  [[nodiscard]] bool write64(uint64_t mc_address, uint64_t value);   // low half first (9.2: entries are little-endian)
  [[nodiscard]] bool read64(uint64_t mc_address, uint64_t* value);
  // `bytes` (a multiple of 4) of `value` repeated.
  [[nodiscard]] bool fill32(uint64_t mc_address, uint64_t bytes, uint32_t value);

  uint64_t mc_start() const { return mc_start_; }
  uint64_t vram_bytes() const { return vram_bytes_; }
  uint64_t visible_bytes() const;
  uint64_t free_bytes();

 private:
  [[nodiscard]] bool fill_locked(uint64_t mc_address, uint64_t bytes, uint32_t value);

  driver::IRegisterSpace& window_;
  uint64_t mc_start_;
  uint64_t vram_bytes_;
  kernel::Mutex mutex_;
  RangeAllocator<512> ranges_;
};

}  // namespace hardware::amd_si
