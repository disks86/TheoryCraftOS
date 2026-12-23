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

// Registration of the GFX9 unit: one PCI pattern per device ID of Vega.md 1.1, display class (VGA 0x00 and "other display" 0x80 alike;
// the Instinct parts report 0x80).
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Device.hpp"

namespace hardware::amd_gfx9 {
namespace {

struct PciMatches {
  driver::PciMatch entries[kPciDeviceIdCount];
};

constexpr PciMatches make_matches() {
  PciMatches out{};
  for (uint32_t i = 0; i < kPciDeviceIdCount; ++i) {
    out.entries[i].vendor = kAmdVendorId;
    out.entries[i].device = kPciDeviceIds[i];
    out.entries[i].device_mask = 0xFFFF;
    out.entries[i].class_code = kPciClassDisplay;
    out.entries[i].subclass = 0xFF;
  }
  return out;
}

constexpr PciMatches kMatches = make_matches();

}  // namespace

UniquePointer<driver::IDriverInstance> create_amd_gfx9(const driver::DriverBindContext& context) {
  if (!context.is_pci() || !context.services.allocator || !context.services.time || !context.services.pci) [[unlikely]] {
    return UniquePointer<driver::IDriverInstance>();
  }
  if (context.pci_device.vendor_id != kAmdVendorId || pci_chip(context.pci_device.device_id) == PciChip::kNone) [[unlikely]] {
    return UniquePointer<driver::IDriverInstance>();
  }
  return UniquePointer<driver::IDriverInstance>::make_as<AmdGfx9Device>(*context.services.allocator, context);
}

void register_amd_gfx9(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "amd-gfx9";
  description.kind = driver::DriverKind::Gpu;
  description.pci = ArrayView<const driver::PciMatch>(kMatches.entries, kPciDeviceIdCount);
  description.create = &create_amd_gfx9;
  description.priority = 1;   // over the generic AMD probe
  (void)registry.add(description);
}

}  // namespace hardware::amd_gfx9
