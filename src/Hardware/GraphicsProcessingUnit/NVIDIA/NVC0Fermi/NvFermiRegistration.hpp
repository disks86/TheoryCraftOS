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

// The Fermi unit's registration (NvFermiRegistration.cpp; docs/Hardware/DriverArchitecture.md 3.14).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_fermi {

// The PCI patterns of the unit: per core ID block of table 1.5, one mask for each of the display sub-classes 0x00 and 0x02. Returns how
// many were written (at most out.size()).
uint32_t nvf_pci_matches(ArrayView<driver::PciMatch> out);

void register_nv_fermi(driver::DriverRegistry& registry);

}  // namespace hardware::nv_fermi
