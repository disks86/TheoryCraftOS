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
// Registration of the GFX8 unit: one PCI pattern per device ID of the generated table (VolcanicIslandsPolaris.md section 1.2).
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisTables.hpp"

namespace hardware::amd_polaris {
namespace {

struct PciMatches {
  driver::PciMatch entries[tables::kPciIdCount];
};

constexpr PciMatches make_matches() {
  PciMatches out{};
  for (uint32_t i = 0; i < tables::kPciIdCount; ++i) {
    out.entries[i].vendor = kAmdVendorId;
    out.entries[i].device = tables::kPciIds[i].device;
    out.entries[i].device_mask = 0xFFFF;
    out.entries[i].class_code = kPciClassDisplay;   // VGA (0x00) and "other display" (0x80) controllers alike
    out.entries[i].subclass = 0xFF;
  }
  return out;
}

constexpr PciMatches kMatches = make_matches();

}  // namespace

UniquePointer<driver::IDriverInstance> create_amd_polaris(const driver::DriverBindContext& context) {
  if (!context.is_pci() || !context.services.allocator || !context.services.time || !context.services.pci) [[unlikely]] {
    return UniquePointer<driver::IDriverInstance>();
  }
  Identity identity;
  if (!identify(context.pci_device.vendor_id, context.pci_device.device_id, 0, 0, 0, &identity)) [[unlikely]] {
    return UniquePointer<driver::IDriverInstance>();
  }
  return UniquePointer<driver::IDriverInstance>::make_as<AmdPolarisDevice>(*context.services.allocator, context);
}

void register_amd_polaris(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "amd-polaris";
  description.kind = driver::DriverKind::Gpu;
  description.pci = ArrayView<const driver::PciMatch>(kMatches.entries, tables::kPciIdCount);
  description.create = &create_amd_polaris;
  description.priority = 1;   // over the generic AMD probe
  (void)registry.add(description);
}

}  // namespace hardware::amd_polaris
