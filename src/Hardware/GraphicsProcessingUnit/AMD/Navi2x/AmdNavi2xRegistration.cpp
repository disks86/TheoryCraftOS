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

// Registration of the GFX10.3 unit: one PCI pattern per device ID listed in Navi2x.md 1.1 and per ID "seen in practice" for the chips
// the reference finds through the display class and the discovery table (Van Gogh 0x163F, Raphael 0x164E, Mendocino 0x1506). A device
// of the display class with another ID is left to the generic AMD probe: binding every AMD display function here would take the other
// generations' devices too. start() still identifies the chip from the discovery table, never from the ID.
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xTables.hpp"

namespace hardware::amd_navi2x {
namespace {

inline constexpr uint32_t kMatchCount = kPciIdCount + kSeenPciIdCount;

struct PciMatches {
  driver::PciMatch entries[kMatchCount];
};

constexpr driver::PciMatch match_for(uint16_t device) {
  driver::PciMatch match{};
  match.vendor = kAmdVendorId;
  match.device = device;
  match.device_mask = 0xFFFF;
  match.class_code = kPciClassDisplay;   // VGA (0x00) and "other display" (0x80) controllers alike
  match.subclass = 0xFF;
  return match;
}

constexpr PciMatches make_matches() {
  PciMatches out{};
  for (uint32_t i = 0; i < kPciIdCount; ++i) out.entries[i] = match_for(kPciIds[i].device);
  for (uint32_t i = 0; i < kSeenPciIdCount; ++i) out.entries[kPciIdCount + i] = match_for(kSeenPciIds[i].device);
  return out;
}

constexpr PciMatches kMatches = make_matches();

}  // namespace

UniquePointer<driver::IDriverInstance> create_amd_navi2x(const driver::DriverBindContext& context) {
  if (!context.is_pci() || !context.services.allocator || !context.services.time || !context.services.pci) [[unlikely]] {
    return UniquePointer<driver::IDriverInstance>();
  }
  if (context.pci_device.vendor_id != kAmdVendorId || chip_from_pci(context.pci_device.device_id) == Chip::kUnknown) [[unlikely]] {
    return UniquePointer<driver::IDriverInstance>();
  }
  return UniquePointer<driver::IDriverInstance>::make_as<AmdNavi2xDevice>(*context.services.allocator, context);
}

void register_amd_navi2x(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "amd-navi2x";
  description.kind = driver::DriverKind::Gpu;
  description.pci = ArrayView<const driver::PciMatch>(kMatches.entries, kMatchCount);
  description.create = &create_amd_navi2x;
  description.priority = 1;   // over the generic AMD probe
  (void)registry.add(description);
}

}  // namespace hardware::amd_navi2x
