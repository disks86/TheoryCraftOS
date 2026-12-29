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

// Registration of the Navi 3x unit (Navi3x.md 18 step 1, A6): one pattern per device id of Navi3x.PciIds.md (vendor 0x1002, display
// class, any subclass), generated into pci::kMatches. The factory also runs AmdgpuCore's identification, which refuses old Radeon ids
// and functions of the wrong class; start() then confirms a GC 11 version from IP discovery and fails cleanly otherwise, so the host
// offers the function to the next unit.
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xPci.hpp"

namespace hardware::amd_navi3x {

UniquePointer<driver::IDriverInstance> create_amd_navi3x(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!context.is_pci() || !services.allocator || !services.time || !services.pci) [[unlikely]] {
    return UniquePointer<driver::IDriverInstance>();
  }
  amd_core::PciIdentity identity;
  identity.vendor = context.pci_device.vendor_id;
  identity.device = context.pci_device.device_id;
  identity.revision = static_cast<uint8_t>(services.pci->read32(context.pci_device.address, 0x08) & 0xFFu);
  identity.class_code = context.pci_device.class_code;
  identity.subclass = context.pci_device.subclass;
  PciIdentification id;
  if (!identify_pci(identity, &id)) [[unlikely]] return UniquePointer<driver::IDriverInstance>();
  return UniquePointer<driver::IDriverInstance>::make_as<AmdNavi3xInstance>(*services.allocator, context);
}

void register_amd_navi3x(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "amd-navi3x";
  description.kind = driver::DriverKind::Gpu;
  description.pci = ArrayView<const driver::PciMatch>(pci::kMatches, sizeof(pci::kMatches) / sizeof(pci::kMatches[0]));
  description.create = &create_amd_navi3x;
  description.priority = 1;   // over a generic AMD probe for the ids it names
  (void)registry.add(description);
}

}  // namespace hardware::amd_navi3x
