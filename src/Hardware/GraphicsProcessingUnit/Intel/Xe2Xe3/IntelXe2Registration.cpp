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

// Registration of the Xe2/Xe3 unit (DriverArchitecture.md 3.14): the PCI matches of docs/Hardware/Intel/Xe2Xe3.md 1.2 and the factory,
// which refuses a context without the services the device needs (PCI, allocator, time, a way to reach the registers) and any function
// match_pci() does not accept (another class, Mesa's extra 0xE215, the forced-only parts).
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Instance.hpp"

namespace hardware::intel_xe2 {

namespace {
UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!services.allocator || !services.time || !services.pci) [[unlikely]] return nullptr;
  if (!services.registers && !services.register_spaces) [[unlikely]] return nullptr;
  if (!context.is_pci()) [[unlikely]] return nullptr;
  const PciDeviceInfo& info = context.pci_device;
  Xe2PciId row{};
  if (match_pci(info.vendor_id, info.device_id, info.class_code, info.subclass, false, &row) != PciMatch::Match) [[unlikely]] return nullptr;
  return UniquePointer<driver::IDriverInstance>::make_as<IntelXe2Instance>(*services.allocator, context);
}
}  // namespace

void register_intel_xe2(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "intel-xe2";
  description.kind = driver::DriverKind::Gpu;
  description.pci = xe2_pci_matches();
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::intel_xe2
