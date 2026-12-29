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

// Registration of the Navi 1x unit: one PCI pattern per device ID of Navi1x.md 1.1 (vendor 0x1002), any class (Cyan Skillfish reports
// itself as a VGA controller, the discrete parts as VGA or "other display"), priority 1 so it wins over the generic AMD probe.
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDevice.hpp"

namespace hardware::amd_navi1x {
namespace {

struct PciMatches {
  driver::PciMatch entries[kPciDeviceCount];
};

// Filled once at registration from the chip table (the registry keeps the view for its lifetime: static storage).
PciMatches g_matches;

}  // namespace

UniquePointer<driver::IDriverInstance> create_amd_navi1x(const driver::DriverBindContext& context) {
  if (!context.is_pci() || !context.services.allocator || !context.services.time || !context.services.pci) [[unlikely]] {
    return UniquePointer<driver::IDriverInstance>();
  }
  if (context.pci_device.vendor_id != kAmdVendorId || chip_for_device(context.pci_device.device_id) == nullptr) [[unlikely]] {
    return UniquePointer<driver::IDriverInstance>();
  }
  return UniquePointer<driver::IDriverInstance>::make_as<AmdNavi1xDevice>(*context.services.allocator, context);
}

void register_amd_navi1x(driver::DriverRegistry& registry) {
  for (uint32_t i = 0; i < kPciDeviceCount; ++i) {
    driver::PciMatch& match = g_matches.entries[i];
    match.vendor = kAmdVendorId;
    match.device = pci_device_id(i);
    match.device_mask = 0xFFFF;
    match.class_code = 0xFF;
    match.subclass = 0xFF;
  }
  driver::DriverDescription description;
  description.name = "amd-navi1x";
  description.kind = driver::DriverKind::Gpu;
  description.pci = ArrayView<const driver::PciMatch>(g_matches.entries, kPciDeviceCount);
  description.create = &create_amd_navi1x;
  description.priority = 1;   // over the generic AMD probe
  (void)registry.add(description);
}

}  // namespace hardware::amd_navi1x
