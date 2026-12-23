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

// Registration of the Gen9 unit (docs/Hardware/DriverArchitecture.md 3.14): one PCI match per device ID of Gen9Skylake.md 1.1 (the
// generated IntelSklDeviceTable.hpp), display class, and the factory.
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklInstance.hpp"

namespace hardware::intel_skl {

namespace {

struct PciMatches {
  driver::PciMatch entries[kDeviceCount];
};

constexpr PciMatches make_matches() {
  PciMatches matches{};
  for (uint32_t i = 0; i < kDeviceCount; ++i) {
    matches.entries[i] = driver::PciMatch{pci::kVendorIntel, kDeviceTable[i].device_id, 0xFFFF, kPciClassDisplay, 0xFF};
  }
  return matches;
}

// Static storage, constant-initialised: the registry keeps the view.
constexpr PciMatches kMatches = make_matches();
static_assert(kMatches.entries[0].device == kDeviceTable[0].device_id);

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!services.allocator || !services.time || !services.pci) [[unlikely]] return nullptr;
  if (!services.registers && !services.register_spaces) [[unlikely]] return nullptr;
  if (!context.is_pci() || !find_device(context.pci_device.device_id)) [[unlikely]] return nullptr;
  return UniquePointer<driver::IDriverInstance>::make_as<IntelSklInstance>(*services.allocator, context);
}

}  // namespace

void register_intel_skl(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "intel-skl";
  description.kind = driver::DriverKind::Gpu;
  description.pci = ArrayView<const driver::PciMatch>(kMatches.entries, kDeviceCount);
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::intel_skl
