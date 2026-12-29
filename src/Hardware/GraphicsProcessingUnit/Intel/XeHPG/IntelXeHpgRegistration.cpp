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

// Registration of the Xe-HPG / Xe-LPG unit (DriverArchitecture.md 3.14): the PCI matches of docs/Hardware/Intel/XeHPG.md 1.2 and the
// factory, which refuses a context without the services the device needs (PCI, allocator, time, a way to reach the registers).
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgInstance.hpp"

namespace hardware::intel_xehpg {

namespace {
UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!services.allocator || !services.time || !services.pci) [[unlikely]] return nullptr;
  if (!services.registers && !services.register_spaces) [[unlikely]] return nullptr;
  if (!context.is_pci()) [[unlikely]] return nullptr;
  if (context.pci_device.vendor_id != kIntelVendor || !find_device(context.pci_device.device_id)) [[unlikely]] return nullptr;
  return UniquePointer<driver::IDriverInstance>::make_as<IntelXeHpgInstance>(*services.allocator, context);
}
}  // namespace

void register_intel_xehpg(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "intel-xehpg";
  description.kind = driver::DriverKind::Gpu;
  description.pci = xehpg_pci_matches();
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::intel_xehpg
