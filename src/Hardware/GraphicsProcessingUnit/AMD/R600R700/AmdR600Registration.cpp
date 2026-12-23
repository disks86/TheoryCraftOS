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

// Registration of the R600/R700 unit (DriverArchitecture.md 3.14): one PCI pattern per device id of the PciIds companion (generated
// table, R600R700.md 1.2), display-class functions only.
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Device.hpp"

namespace hardware::amd_r600 {
namespace {

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600PciIds.inc"

constexpr uint32_t kRowCount = sizeof(kDeviceRows) / sizeof(kDeviceRows[0]);

struct PciMatches {
  driver::PciMatch entries[kRowCount];
};

constexpr PciMatches make_matches() {
  PciMatches out{};
  for (uint32_t i = 0; i < kRowCount; ++i) {
    out.entries[i].vendor = kAmdVendorId;
    out.entries[i].device = kDeviceRows[i].device;
    out.entries[i].device_mask = 0xFFFF;
    out.entries[i].class_code = kPciClassDisplay;   // VGA (0x00) and "other display" (0x80, the second function of X2 boards) alike
    out.entries[i].subclass = 0xFF;
  }
  return out;
}

constexpr PciMatches kMatches = make_matches();

}  // namespace

UniquePointer<driver::IDriverInstance> create_amd_r600(const driver::DriverBindContext& context) {
  if (!context.is_pci() || !context.services.allocator || !context.services.time || !context.services.pci) [[unlikely]] {
    return UniquePointer<driver::IDriverInstance>();
  }
  AmdR600DeviceRow row;
  if (context.pci_device.vendor_id != kAmdVendorId || !AmdR600Chip::find_row(context.pci_device.device_id, &row)) [[unlikely]] {
    return UniquePointer<driver::IDriverInstance>();
  }
  return UniquePointer<driver::IDriverInstance>::make_as<AmdR600Device>(*context.services.allocator, context);
}

void register_amd_r600(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "amd-r600";
  description.kind = driver::DriverKind::Gpu;
  description.pci = ArrayView<const driver::PciMatch>(kMatches.entries, kRowCount);
  description.create = &create_amd_r600;
  description.priority = 1;   // over a generic AMD probe
  (void)registry.add(description);
}

}  // namespace hardware::amd_r600
