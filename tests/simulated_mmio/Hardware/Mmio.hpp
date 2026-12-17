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

// Takes the place of src/Hardware/Mmio.hpp in a test that has this folder before src on its include path: every register access of the driver is a call of the
// simulated device that has the address, so that a register can act at once, like a real one, and can tell a wrong access. The members are the real class's.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <map>

namespace hardware {

class ISimulatedRegisters {
 public:
  virtual uint64_t read(uint64_t offset, uint32_t bytes) = 0;
  virtual void write(uint64_t offset, uint32_t bytes, uint64_t value) = 0;

 protected:
  ~ISimulatedRegisters() = default;
};
// By the address of the first register. Changed only while no driver runs.
inline std::map<uint64_t, ISimulatedRegisters*> g_simulated_registers;

class MmioRegion {
 public:
  constexpr MmioRegion() = default;
  constexpr MmioRegion(uint64_t address, uint64_t length) : address_(address), length_(length) {}
  bool valid() const { return length_ != 0; }
  uint64_t address() const { return address_; }
  uint64_t length() const { return length_; }

  uint32_t read32(uint64_t offset) const { return static_cast<uint32_t>(device(offset, 4).read(offset, 4)); }
  uint64_t read64(uint64_t offset) const { return device(offset, 8).read(offset, 8); }
  void write32(uint64_t offset, uint32_t value) const { device(offset, 4).write(offset, 4, value); }
  void write64(uint64_t offset, uint64_t value) const { device(offset, 8).write(offset, 8, value); }
  void update32(uint64_t offset, uint32_t mask, uint32_t value) const { write32(offset, (read32(offset) & ~mask) | (value & mask)); }
  void set_bits32(uint64_t offset, uint32_t bits) const { update32(offset, bits, bits); }
  void clear_bits32(uint64_t offset, uint32_t bits) const { update32(offset, bits, 0); }
  bool wait32(uint64_t offset, uint32_t mask, uint32_t expected, uint32_t attempts) const {
    for (uint32_t i = 0; i < attempts; ++i)
      if ((read32(offset) & mask) == expected) return true;
    return false;
  }

 private:
  ISimulatedRegisters& device(uint64_t offset, uint64_t bytes) const {
    const auto found = g_simulated_registers.find(address_);
    if (found == g_simulated_registers.end() || offset % bytes || offset > length_ || bytes > length_ - offset) {
      printf("bad register access: window %llx, offset %llx\n", static_cast<unsigned long long>(address_), static_cast<unsigned long long>(offset));
      abort();
    }
    return *found->second;
  }
  uint64_t address_ = 0, length_ = 0;
};

}  // namespace hardware
