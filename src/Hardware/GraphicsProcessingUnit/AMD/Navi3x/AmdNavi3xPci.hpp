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

// PCI identification of the GC 11 parts (Navi3x.md 1.1, 4, Navi3x.PciIds.md): the device ids this unit takes, the product name by device
// and PCI revision, and the match through AmdgpuCore's identification (which refuses old Radeon ids and wrong classes). The GC version
// that selects the programming model comes from IP discovery, never from this table: the table only names the product.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xPciIds.hpp"

namespace hardware::amd_navi3x {

// The device of an id (binary search), or null.
const pci::Device* pci_device(uint16_t device);
// The libdrm product name of (device, PCI revision), or null when libdrm lists none (then the device name stands).
const char* product_name(uint16_t device, uint8_t revision);

struct PciIdentification {
  const pci::Device* device = nullptr;
  const char* product = nullptr;   // null: no product name for this revision
  amd_core::PciMatch core;         // what AmdgpuCore's match_pci answered
};
// True for a function this unit drives: vendor 0x1002, a device id of the table, a display-class function AmdgpuCore accepts.
[[nodiscard]] bool identify_pci(const amd_core::PciIdentity& identity, PciIdentification* out);

}  // namespace hardware::amd_navi3x
