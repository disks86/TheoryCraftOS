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

// Registration of the Gen2/Gen3 unit (DriverArchitecture.md 3.14): the PCI matches of docs/Hardware/Intel/Gen3.md section 1 and the factory.
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Instance.hpp"

namespace hardware::intel_gen3 {

namespace {

// Section 1: vendor 0x8086, class 0x03 (display), one entry per device ID.
constexpr driver::PciMatch kDevices[] = {
    {0x8086, 0x3577, 0xFFFF, 0x03}, {0x8086, 0x2562, 0xFFFF, 0x03}, {0x8086, 0x3582, 0xFFFF, 0x03}, {0x8086, 0x358e, 0xFFFF, 0x03},
    {0x8086, 0x2572, 0xFFFF, 0x03}, {0x8086, 0x2582, 0xFFFF, 0x03}, {0x8086, 0x258a, 0xFFFF, 0x03}, {0x8086, 0x2592, 0xFFFF, 0x03},
    {0x8086, 0x2772, 0xFFFF, 0x03}, {0x8086, 0x27a2, 0xFFFF, 0x03}, {0x8086, 0x27ae, 0xFFFF, 0x03}, {0x8086, 0x29c2, 0xFFFF, 0x03},
    {0x8086, 0x29b2, 0xFFFF, 0x03}, {0x8086, 0x29d2, 0xFFFF, 0x03}, {0x8086, 0xa001, 0xFFFF, 0x03}, {0x8086, 0xa011, 0xFFFF, 0x03},
};

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  if (!context.services.allocator || !context.services.time || !context.services.pci) [[unlikely]] return nullptr;
  if (!context.services.registers && !context.services.register_spaces) [[unlikely]] return nullptr;
  if (!context.is_pci() || !find_chip(context.pci_device.device_id)) [[unlikely]] return nullptr;
  return UniquePointer<driver::IDriverInstance>::make_as<IntelGen3Instance>(*context.services.allocator, context);
}

}  // namespace

ArrayView<const driver::PciMatch> intel_gen3_pci_matches() { return ArrayView<const driver::PciMatch>(kDevices); }

void register_intel_gen3(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "intel-gen3";
  description.kind = driver::DriverKind::Gpu;
  description.pci = intel_gen3_pci_matches();
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::intel_gen3
