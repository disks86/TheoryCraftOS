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

// Registration of the Gen8 unit (DriverArchitecture.md 3.14): the PCI matches of docs/Hardware/Intel/Gen8Broadwell.md section 1 and the
// factory.
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Display.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8GraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Instance.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Video.hpp"

namespace hardware::intel_gen8 {

namespace {

// Section 1: vendor 0x8086, class 0x03 (display), one entry per device ID, in the table's order (1.1 Broadwell, then 1.2 Cherryview).
constexpr driver::PciMatch kMatches[] = {
    {kIntelVendor, 0x1602, 0xFFFF, 0x03}, {kIntelVendor, 0x1606, 0xFFFF, 0x03}, {kIntelVendor, 0x160a, 0xFFFF, 0x03},
    {kIntelVendor, 0x160b, 0xFFFF, 0x03}, {kIntelVendor, 0x160d, 0xFFFF, 0x03}, {kIntelVendor, 0x160e, 0xFFFF, 0x03},
    {kIntelVendor, 0x1612, 0xFFFF, 0x03}, {kIntelVendor, 0x1616, 0xFFFF, 0x03}, {kIntelVendor, 0x161a, 0xFFFF, 0x03},
    {kIntelVendor, 0x161b, 0xFFFF, 0x03}, {kIntelVendor, 0x161d, 0xFFFF, 0x03}, {kIntelVendor, 0x161e, 0xFFFF, 0x03},
    {kIntelVendor, 0x1622, 0xFFFF, 0x03}, {kIntelVendor, 0x1626, 0xFFFF, 0x03}, {kIntelVendor, 0x162a, 0xFFFF, 0x03},
    {kIntelVendor, 0x162b, 0xFFFF, 0x03}, {kIntelVendor, 0x162d, 0xFFFF, 0x03}, {kIntelVendor, 0x162e, 0xFFFF, 0x03},
    {kIntelVendor, 0x1632, 0xFFFF, 0x03}, {kIntelVendor, 0x1636, 0xFFFF, 0x03}, {kIntelVendor, 0x163a, 0xFFFF, 0x03},
    {kIntelVendor, 0x163b, 0xFFFF, 0x03}, {kIntelVendor, 0x163d, 0xFFFF, 0x03}, {kIntelVendor, 0x163e, 0xFFFF, 0x03},
    {kIntelVendor, 0x22b0, 0xFFFF, 0x03}, {kIntelVendor, 0x22b1, 0xFFFF, 0x03}, {kIntelVendor, 0x22b2, 0xFFFF, 0x03},
    {kIntelVendor, 0x22b3, 0xFFFF, 0x03},
};
static_assert(sizeof(kMatches) / sizeof(kMatches[0]) == 28, "one match per device of section 1 (24 Broadwell, 4 Cherryview)");

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  if (!context.services.allocator || !context.services.time || !context.services.pci) [[unlikely]] return nullptr;
  if (!context.services.registers && !context.services.register_spaces) [[unlikely]] return nullptr;
  const PciDeviceInfo& info = context.pci_device;
  if (!context.is_pci() || info.vendor_id != kIntelVendor || info.class_code != IntelGen8Instance::kDisplayClass ||
      gen8_find_device(info.device_id) == nullptr) [[unlikely]]
    return nullptr;
  UniquePointer<IntelGen8Instance> instance = UniquePointer<IntelGen8Instance>::make(*context.services.allocator, context);
  if (!instance) [[unlikely]] return nullptr;
  instance->set_display_factory(&gen8_make_display);   // section 12: the DisplayLegacy unit's display on this function
  instance->set_video_factory(&gen8_make_video);       // section 13: the video codec engines
  instance->set_graphics_factory(&gen8_make_graphics); // section 11: the render engine as a 3D device
  return UniquePointer<driver::IDriverInstance>(static_cast<UniquePointer<IntelGen8Instance>&&>(instance));
}

}  // namespace

ArrayView<const driver::PciMatch> intel_gen8_pci_matches() { return ArrayView<const driver::PciMatch>(kMatches); }

void register_intel_gen8(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "intel-gen8";
  description.kind = driver::DriverKind::Gpu;
  description.pci = intel_gen8_pci_matches();
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::intel_gen8
