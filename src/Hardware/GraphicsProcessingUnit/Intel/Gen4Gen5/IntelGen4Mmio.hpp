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

// Register access as section 6 of docs/Hardware/Intel/Gen4Gen5.md asks for it, over the MemoryAndSubmission library's IntelMemUncore:
//
//  - Ironlake render standby wake: every access is preceded by a write of 0 to MI_MODE (0x209C). The 32-bit accesses go through the
//    uncore's raw accessors, which make that write themselves (these chips have no forcewake wells, so nothing else is needed); the 8- and
//    16-bit accesses (DEUC, MEMSWCTL, PMMISC, TSC1, VIDSTART, ...) make it here before the narrow cycle.
//  - Masked registers (MI_MODE, INSTPM, CACHE_MODE_0/1, _3D_CHICKEN*, MI_ARB_STATE, ECOSKPD) are never read-modify-written: masked_set and
//    masked_clear write the enable bits and the value in one dword.
//  - Posting reads: posting_read() reads a register back and drops the value.
//
// Not synchronized: the owner serializes sequences (as for every register space).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_gen4 {

class IntelGen4Mmio {
 public:
  explicit IntelGen4Mmio(intel_mem::IntelMemUncore& uncore)
      : uncore_(uncore), ironlake_(uncore.device().platform == intel_mem::Platform::Ironlake) {}

  uint32_t read32(uint32_t offset) { return uncore_.raw_read32(offset); }
  void write32(uint32_t offset, uint32_t value) { uncore_.raw_write32(offset, value); }
  uint16_t read16(uint32_t offset) {
    wake();
    return uncore_.bar0().read16(offset);
  }
  void write16(uint32_t offset, uint16_t value) {
    wake();
    uncore_.bar0().write16(offset, value);
  }
  uint8_t read8(uint32_t offset) {
    wake();
    return uncore_.bar0().read8(offset);
  }
  void write8(uint32_t offset, uint8_t value) {
    wake();
    uncore_.bar0().write8(offset, value);
  }
  void posting_read(uint32_t offset) { (void)read32(offset); }

  // Masked registers: bits 31:16 enable bits 15:0.
  void masked_set(uint32_t offset, uint16_t bits) { write32(offset, (uint32_t{bits} << 16) | bits); }
  void masked_clear(uint32_t offset, uint16_t bits) { write32(offset, uint32_t{bits} << 16); }
  static constexpr uint32_t masked_set_value(uint16_t bits) { return (uint32_t{bits} << 16) | bits; }
  static constexpr uint32_t masked_clear_value(uint16_t bits) { return uint32_t{bits} << 16; }

  // 64-bit counters (TIMESTAMP, the statistics counters): high, low, high, retried while the high half changes.
  uint64_t read64(uint32_t offset) {
    uint32_t high = read32(offset + 4);
    uint32_t low = 0;
    for (uint32_t attempt = 0; attempt < 3; ++attempt) {
      low = read32(offset);
      const uint32_t again = read32(offset + 4);
      if (again == high) break;
      high = again;
    }
    return (uint64_t{high} << 32) | low;
  }

  bool ironlake() const { return ironlake_; }
  intel_mem::IntelMemUncore& uncore() { return uncore_; }
  driver::ITimeSource& time() { return uncore_.time(); }
  const intel_mem::IntelMemDevice& device() const { return uncore_.device(); }

 private:
  void wake() {
    if (ironlake_) uncore_.bar0().write32(intel_mem::IntelMemUncore::kIronlakeWake, 0);
  }

  intel_mem::IntelMemUncore& uncore_;
  bool ironlake_;
};

}  // namespace hardware::intel_gen4
