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

// The SVGA II I/O BAR as a driver::IRegisterSpace (Svga.md 4, 6.1): offset n is I/O port base + n, accessed with in/out of the width asked for. The
// shared layer has no I/O-port space (it is MMIO only), and the SVGA II registers are ports, so the unit carries this one. Only x86 has I/O ports: on
// any other architecture every read answers all-ones and every write is dropped (SVGA II exists only on x86, Svga.md 1), and open() refuses.
//
// A host test never builds one: it lends its device model through DriverServices::register_spaces instead (VmwSvgaRegistration.cpp asks that first).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"

namespace hardware::vmw_svga {

class VmwSvgaPortSpace final : public driver::IRegisterSpace {
 public:
  constexpr VmwSvgaPortSpace() = default;
  // False where there are no I/O ports, or when the range does not fit the 16-bit port space.
  [[nodiscard]] bool open(uint32_t base, uint32_t ports);
  bool valid() const { return ports_ != 0; }

  uint64_t read(uint64_t offset, uint8_t bytes) override;
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override;
  uint64_t length() const override { return ports_; }

 private:
  uint16_t base_ = 0;
  uint32_t ports_ = 0;
};

}  // namespace hardware::vmw_svga
