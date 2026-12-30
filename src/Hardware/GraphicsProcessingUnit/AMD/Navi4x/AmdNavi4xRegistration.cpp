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

// Registration of the Navi 4x unit (docs/Hardware/AMD/Navi4x.md section 1). The kernel driver of the reference matches every AMD display
// function and identifies the chip by IP discovery; the device ids appear only in name tables. Two kinds of pattern follow from that:
//
//   - the three device ids of section 1 (0x7550, 0x7551, 0x7590), display class, priority 1 (over a generic AMD probe);
//   - any AMD display function, priority -1 (below every unit that names its ids), whose factory takes only an id the AmdgpuCore PCI table
//     does not know (amd_core::match_pci answers kClass: "identified later through IP discovery") and that no refused-id rule covers.
//
// In both cases start() confirms GC 12.0.0 / 12.0.1 from the discovery table and fails cleanly otherwise, so the host offers the
// function to the next unit.
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xVideoCodec.hpp"

namespace hardware::amd_navi4x {
namespace {

constexpr uint16_t kRevisionDword = 0x08;
constexpr uint32_t kClassPattern = 3;   // index of the class-wide pattern in kMatches

constexpr driver::PciMatch kMatches[] = {
    {amd_core::kAmdVendorId, 0x7550, 0xFFFF, kPciClassDisplay, 0xFF},   // Navi 48: RX 9070 XT / GRE / 9070
    {amd_core::kAmdVendorId, 0x7551, 0xFFFF, kPciClassDisplay, 0xFF},   // Navi 48: AI PRO R9700 / R9700S / R9600D
    {amd_core::kAmdVendorId, 0x7590, 0xFFFF, kPciClassDisplay, 0xFF},   // Navi 44: RX 9060 XT / XT LP / 9060 / 9050
    {amd_core::kAmdVendorId, 0x0000, 0x0000, kPciClassDisplay, 0xFF},   // any AMD display function: checked in create()
};
static_assert(kMatches[kClassPattern].device_mask == 0, "the class-wide pattern is the last one");

}  // namespace

UniquePointer<driver::IDriverInstance> create_amd_navi4x(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!context.is_pci() || !services.allocator || !services.time || !services.pci) [[unlikely]] {
    return UniquePointer<driver::IDriverInstance>();
  }
  const PciDeviceInfo& pci = context.pci_device;
  if (pci.vendor_id != amd_core::kAmdVendorId || pci.class_code != kPciClassDisplay) [[unlikely]] {
    return UniquePointer<driver::IDriverInstance>();
  }
  if (context.match_index == kClassPattern) {
    amd_core::PciIdentity identity;
    identity.vendor = pci.vendor_id;
    identity.device = pci.device_id;
    identity.revision = static_cast<uint8_t>(services.pci->read32(pci.address, kRevisionDword) & 0xFFu);
    identity.class_code = pci.class_code;
    identity.subclass = pci.subclass;
    // A device of the AmdgpuCore table is a known chip of another generation; a refused id belongs to the radeon driver.
    if (amd_core::match_pci(identity).kind != amd_core::MatchKind::kClass) return UniquePointer<driver::IDriverInstance>();
  }
  // The upper video interface (H6b) comes with the registration: only this source links the VideoCodecs device and its codecs.
  return UniquePointer<driver::IDriverInstance>::make_as<AmdNavi4xDevice>(*services.allocator, context, &create_amd_navi4x_video_codec);
}

void register_amd_navi4x(driver::DriverRegistry& registry) {
  driver::DriverDescription named;
  named.name = "amd-navi4x";
  named.kind = driver::DriverKind::Gpu;
  named.pci = ArrayView<const driver::PciMatch>(kMatches, kClassPattern);
  named.create = &create_amd_navi4x;
  named.priority = 1;
  (void)registry.add(named);

  // The class-wide pattern as a second description: its own priority, and match_index 0 there. The factory below tells the two apart.
  driver::DriverDescription by_class;
  by_class.name = "amd-navi4x-discovery";
  by_class.kind = driver::DriverKind::Gpu;
  by_class.pci = ArrayView<const driver::PciMatch>(&kMatches[kClassPattern], 1);
  by_class.create = &create_amd_navi4x_by_class;
  by_class.priority = -1;
  (void)registry.add(by_class);
}

UniquePointer<driver::IDriverInstance> create_amd_navi4x_by_class(const driver::DriverBindContext& context) {
  driver::DriverBindContext adjusted = context;
  adjusted.match_index = kClassPattern;
  return create_amd_navi4x(adjusted);
}

}  // namespace hardware::amd_navi4x
