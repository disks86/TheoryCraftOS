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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenWindows.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDefs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"

namespace hardware::amd_evergreen {

bool AmdEvergreenSmcSram::fits(uint32_t address, uint64_t bytes) const {
  if ((address & 3) != 0) [[unlikely]] return false;
  return address <= limit_ && bytes <= uint64_t{limit_} - address;
}

void AmdEvergreenSmcSram::select(uint32_t address) {
  mmio_.write32(defs::kSmcSramAddr, (address & 0xFFFF) | defs::kSmcSramAutoIncDis);
}

bool AmdEvergreenSmcSram::write(uint32_t address, uint32_t value) {
  if (!fits(address, 4)) [[unlikely]] return false;
  kernel::ScopedMutex guard(lock_);
  select(address);
  mmio_.write32(defs::kSmcSramData, value);
  return true;
}

bool AmdEvergreenSmcSram::read(uint32_t address, uint32_t* value) {
  if (!fits(address, 4)) [[unlikely]] return false;
  kernel::ScopedMutex guard(lock_);
  select(address);
  *value = mmio_.read32(defs::kSmcSramData);
  return true;
}

void AmdEvergreenSmcSram::clear() {
  kernel::ScopedMutex guard(lock_);
  for (uint32_t address = 0; address < limit_; address += 4) {
    select(address);
    mmio_.write32(defs::kSmcSramData, 0);
  }
}

bool AmdEvergreenSmcSram::copy_big_endian(uint32_t address, ConstByteView bytes) {
  if (!fits(address, bytes.size())) [[unlikely]] return false;
  kernel::ScopedMutex guard(lock_);
  const uint64_t whole = bytes.size() & ~uint64_t{3};
  uint32_t at = address;
  for (uint64_t i = 0; i < whole; i += 4, at += 4) {
    const uint32_t word = (uint32_t{bytes[i]} << 24) | (uint32_t{bytes[i + 1]} << 16) | (uint32_t{bytes[i + 2]} << 8) | bytes[i + 3];
    select(at);
    mmio_.write32(defs::kSmcSramData, word);
  }
  const uint64_t tail = bytes.size() - whole;
  if (tail != 0) {
    // The tail's bytes take the high-order positions (big-endian); the rest of the dword keeps what SRAM holds.
    select(at);
    uint32_t word = mmio_.read32(defs::kSmcSramData);
    for (uint64_t k = 0; k < tail; ++k) {
      const uint32_t shift = 24 - 8 * static_cast<uint32_t>(k);
      word = (word & ~(0xFFu << shift)) | (uint32_t{bytes[whole + k]} << shift);
    }
    select(at);
    mmio_.write32(defs::kSmcSramData, word);
  }
  return true;
}

bool read_register_allowed(const AmdEvergreenChip& chip, uint32_t reg) {
  using namespace reg::eg;
  bool allowed = reg == kGrbmStatus || reg == kGrbmStatusSe0 || reg == kGrbmStatusSe1 || reg == kSrbmStatus ||
                 reg == kSrbmStatus2 || reg == kDmaStatusReg || reg == kUvdStatus;
  allowed |= chip.cayman_path() && reg == kDmaStatusReg + 0x800;
  return allowed;
}

}  // namespace hardware::amd_evergreen
