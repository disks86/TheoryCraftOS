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

// What every bring-up sequence of the unit works on: the register aperture, RadeonKmsCore's register access (for its index/data
// windows: CG, PIF PHY, RCU, Trinity SMC, each with its own lock), the clock and the chip. Non-owning; every object outlives the
// sequences that use it.
#pragma once
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisterAccess.hpp"

namespace hardware::amd_evergreen {

struct AmdEvergreenHardware {
  driver::IRegisterSpace& mmio;
  amd_radeon::AmdRadeonRegisterAccess& windows;
  driver::ITimeSource& time;
  const AmdEvergreenChip& chip;
};

// 7.2: the PCIe maximum read request of the GPU's PCIe capability (Device Control bits 14:12). The registration implements it over the
// PCI configuration space; the tests with a fake.
class IAmdEvergreenPcieCapability {
 public:
  // The current setting in bytes (128 .. 4096; an illegal encoding gives 8192 or 16384); false when the device has no PCIe capability.
  [[nodiscard]] virtual bool max_read_request(uint32_t* bytes) = 0;
  [[nodiscard]] virtual bool set_max_read_request(uint32_t bytes) = 0;

 protected:
  ~IAmdEvergreenPcieCapability() = default;
};

}  // namespace hardware::amd_evergreen
