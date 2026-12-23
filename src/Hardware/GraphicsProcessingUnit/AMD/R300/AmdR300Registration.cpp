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

// Registration of the R300 unit (DriverArchitecture.md 3.14): one PCI pattern per device ID of the PciIds companion (the generated
// AmdR300DeviceTable.inc through device_at()), ATI vendor, display-class functions of any subclass.
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Instance.hpp"

namespace hardware::amd_r300 {
namespace {

struct PciMatches {
  driver::PciMatch entries[kDeviceCount];
  uint32_t count = 0;
};

PciMatches build_matches() {
  PciMatches out{};
  for (uint32_t i = 0; i < kDeviceCount; ++i) {
    DeviceRecord record;
    if (!device_at(i, &record)) [[unlikely]] break;
    driver::PciMatch& match = out.entries[out.count++];
    match.vendor = pci_cfg::kVendorAti;
    match.device = record.device;
    match.device_mask = 0xFFFF;
    match.class_code = kPciClassDisplay;
    match.subclass = 0xFF;
  }
  return out;
}

// Static storage: the registry keeps the view.
PciMatches g_matches;

}  // namespace

void register_amd_r300(driver::DriverRegistry& registry) {
  if (g_matches.count == 0) g_matches = build_matches();
  driver::DriverDescription description;
  description.name = "amd-r300";
  description.kind = driver::DriverKind::Gpu;
  description.pci = ArrayView<const driver::PciMatch>(g_matches.entries, g_matches.count);
  description.create = &create_amd_r300;
  description.priority = 1;   // over a generic AMD probe
  (void)registry.add(description);
}

}  // namespace hardware::amd_r300
