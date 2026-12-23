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

// Registration of the Sandy Bridge unit (DriverArchitecture.md 3.14): the PCI matches of docs/Hardware/Intel/Gen6SandyBridge.md section
// 1 and the factory.
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Instance.hpp"

namespace hardware::intel_gen6 {

namespace {

// Section 1: vendor 0x8086, class 0x03 (display), one entry per device ID, in the table's order.
constexpr driver::PciMatch kMatches[] = {
    {kIntelVendor, 0x0102, 0xFFFF, 0x03}, {kIntelVendor, 0x010A, 0xFFFF, 0x03}, {kIntelVendor, 0x0112, 0xFFFF, 0x03},
    {kIntelVendor, 0x0122, 0xFFFF, 0x03}, {kIntelVendor, 0x0106, 0xFFFF, 0x03}, {kIntelVendor, 0x0116, 0xFFFF, 0x03},
    {kIntelVendor, 0x0126, 0xFFFF, 0x03},
};
static_assert(sizeof(kMatches) / sizeof(kMatches[0]) == kDeviceCount, "one match per device of section 1");

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  if (!context.services.allocator || !context.services.time || !context.services.pci) [[unlikely]] return nullptr;
  if (!context.services.registers && !context.services.register_spaces) [[unlikely]] return nullptr;
  const PciDeviceInfo& info = context.pci_device;
  // The revision is read by start(); 8 here only keeps identify() from caring.
  if (!context.is_pci() || !identify(info.vendor_id, info.device_id, info.class_code, info.subclass, 8).has_value()) [[unlikely]] return nullptr;
  return UniquePointer<driver::IDriverInstance>::make_as<IntelGen6Instance>(*context.services.allocator, context);
}

}  // namespace

ArrayView<const driver::PciMatch> intel_gen6_pci_matches() { return ArrayView<const driver::PciMatch>(kMatches); }

void register_intel_gen6(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "intel-gen6";
  description.kind = driver::DriverKind::Gpu;
  description.pci = intel_gen6_pci_matches();
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::intel_gen6
