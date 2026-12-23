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

// The PMC interrupt tree of a Fermi GPU (docs/Hardware/Nvidia/NVC0Fermi.md section 14.1, MSI re-arm of 4.2): arming the stall and
// non-stall trees with only the handled units enabled, and the top of the interrupt routine (disarm, read both status words, dispatch the
// pending handled units lowest bit first, mask any unit that fires without a handler so it cannot storm, re-arm, re-arm MSI).
//
// The routine runs in the interrupt path: it takes no lock and allocates nothing; the unit handlers it calls must obey the same rules
// (they are the fast halves; deferred work is queued by them).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"

namespace hardware::nv_fermi {

// One unit handler per PMC bit (14.1). Called with the bit number (0-31) of a pending stall-tree unit that is in the handled mask.
class INvFermiUnitInterruptHandler {
 public:
  virtual void on_unit_interrupt(uint32_t bit) = 0;

 protected:
  // Not virtual and not public: the kernel has no operator delete (DriverArchitecture.md 8).
  constexpr INvFermiUnitInterruptHandler() = default;
  ~INvFermiUnitInterruptHandler() = default;
};

// Arms the trees: 0x000640 = `handled_mask` (nvf_pmc_handled_mask), 0x000644 = 0 (nouveau routes every Fermi source on the stall tree),
// then 0x000140 = 1 and 0x000144 = 1.
void nvf_pmc_interrupt_arm(driver::IRegisterSpace& bar0, uint32_t handled_mask);
// Disarms both global enables (teardown, suspend): 0x140 = 0x144 = 0, read back.
void nvf_pmc_interrupt_disarm(driver::IRegisterSpace& bar0);

struct NvFermiPmcInterrupt {
  uint32_t stall = 0;          // 0x000100 as read
  uint32_t nonstall = 0;       // 0x000104 as read
  uint32_t dispatched = 0;     // the bits handed to the handler
  uint32_t masked = 0;         // pending bits without a handler, now cleared from 0x000640
  bool device_lost = false;    // 0x000100 read all-ones: the trees are left disarmed
};

// The interrupt routine's top half. `handled_mask` is what was armed (the caller's copy; 0x000640 is narrowed by `masked` here, and the
// caller drops those bits from its copy). `msi`: the function uses MSI and needs the re-arm of 4.2.
NvFermiPmcInterrupt nvf_pmc_interrupt(const NvFermiChip& chip, driver::IRegisterSpace& bar0, uint32_t handled_mask, bool msi,
                                      INvFermiUnitInterruptHandler& handler);

}  // namespace hardware::nv_fermi
