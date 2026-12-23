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

// Registration of the Gen11 unit (DriverArchitecture.md 3.14): the PCI matches of docs/Hardware/Intel/Gen11IceLake.md 1 and the factory.
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclInstance.hpp"

namespace hardware::intel_icl {

namespace {

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!services.allocator || !services.time || !services.pci) [[unlikely]] return nullptr;
  if (!services.registers && !services.register_spaces) [[unlikely]] return nullptr;
  if (!context.is_pci() || !find_device(context.pci_device.device_id)) [[unlikely]] return nullptr;
  return UniquePointer<driver::IDriverInstance>::make_as<IntelIclInstance>(*services.allocator, context);
}

}  // namespace

void register_intel_icl(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "intel-icl";
  description.kind = driver::DriverKind::Gpu;
  description.pci = pci_matches();
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::intel_icl
