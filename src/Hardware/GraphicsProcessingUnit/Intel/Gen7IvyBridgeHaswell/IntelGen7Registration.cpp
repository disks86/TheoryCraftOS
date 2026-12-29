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

// Registration of the Gen7 unit (DriverArchitecture.md 3.14): one PCI match per device ID of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md
// section 1 (the generated table, Ivy Bridge, Bay Trail and Haswell), class 0x03, and the factory.
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Instance.hpp"

namespace hardware::intel_gen7 {

namespace {

struct MatchTable {
  driver::PciMatch entries[doc::kPciIdCount];
};

constexpr MatchTable make_matches() {
  MatchTable table{};
  for (uint32_t i = 0; i < doc::kPciIdCount; ++i) table.entries[i] = driver::PciMatch{kIntelVendor, doc::kPciIds[i].device, 0xFFFF, kClassDisplay, 0xFF};
  return table;
}

constexpr MatchTable kMatches = make_matches();
static_assert(sizeof(doc::kPciIds) / sizeof(doc::kPciIds[0]) == doc::kPciIdCount, "one match per device ID of section 1");

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  if (!context.services.allocator || !context.services.time || !context.services.pci) [[unlikely]] return nullptr;
  if (!context.services.registers && !context.services.register_spaces) [[unlikely]] return nullptr;
  const PciDeviceInfo& info = context.pci_device;
  Gen7Variant variant;
  if (!context.is_pci() || info.vendor_id != kIntelVendor || info.class_code != kClassDisplay || !variant_of_device(info.device_id, &variant))
      [[unlikely]]
    return nullptr;
  return UniquePointer<driver::IDriverInstance>::make_as<IntelGen7Instance>(*context.services.allocator, context);
}

}  // namespace

ArrayView<const driver::PciMatch> intel_gen7_pci_matches() { return ArrayView<const driver::PciMatch>(kMatches.entries); }

void register_intel_gen7(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "intel-gen7";
  description.kind = driver::DriverKind::Gpu;
  description.pci = intel_gen7_pci_matches();
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::intel_gen7
