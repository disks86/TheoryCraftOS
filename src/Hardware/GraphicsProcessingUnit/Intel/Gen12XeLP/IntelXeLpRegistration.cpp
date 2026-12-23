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

// Registration of the Xe-LP unit (DriverArchitecture.md 3.14): the PCI matches of docs/Hardware/Intel/Gen12XeLP.md 1.1 (generated table)
// and the factory, which refuses a context without the services the instance needs.
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpInstance.hpp"

namespace hardware::intel_xelp {

namespace {
UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!services.allocator || !services.time || !services.pci) [[unlikely]] return nullptr;
  if (!services.registers && !services.register_spaces) [[unlikely]] return nullptr;
  if (!context.is_pci()) [[unlikely]] return nullptr;
  XeLpIdentity probe_identity;
  // The revision does not decide whether the part is one of ours: any revision of a listed ID is.
  if (!identify(context.pci_device.vendor_id, context.pci_device.device_id, 0, &probe_identity)) [[unlikely]] return nullptr;
  return UniquePointer<driver::IDriverInstance>::make_as<IntelXeLpInstance>(*services.allocator, context);
}
}  // namespace

void register_intel_xelp(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "intel-xelp";
  description.kind = driver::DriverKind::Gpu;
  description.pci = xelp_pci_matches();
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::intel_xelp
