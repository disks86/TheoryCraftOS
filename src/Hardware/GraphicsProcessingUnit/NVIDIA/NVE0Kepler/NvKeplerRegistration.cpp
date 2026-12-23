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

// register_nv_kepler(): the Kepler GPUs as a driver unit (docs/Hardware/Nvidia/NVE0Kepler.md section 4, PciIds companion,
// DriverArchitecture.md 3.14). The description matches vendor 0x10de, display class 0x03, and the five envytools device-ID ranges of
// the PciIds companion (0x0fc0-0x0fff GK107, 0x1000-0x103f GK110/GK110B, 0x1180-0x11bf GK104, 0x11c0-0x11ff GK106, 0x1280-0x12bf
// GK208/GK208B); every ID of the companion's table lies in its die's range (checked below at compile time). The chip itself is
// identified from PMC_BOOT_0 (1.2), which refuses anything outside table 1.1. The HDMI audio functions (class 0x04) do not match.
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerPciIds.hpp"

namespace hardware::nv_kepler {

namespace {

struct NvKeplerPciRange {
  uint16_t first, last;
  NvKeplerIdRange range;
};
constexpr NvKeplerPciRange kRanges[] = {
    {0x0fc0, 0x0fff, NvKeplerIdRange::Gk107}, {0x1000, 0x103f, NvKeplerIdRange::Gk110}, {0x1180, 0x11bf, NvKeplerIdRange::Gk104},
    {0x11c0, 0x11ff, NvKeplerIdRange::Gk106}, {0x1280, 0x12bf, NvKeplerIdRange::Gk208},
};
constexpr uint32_t kRangeCount = sizeof(kRanges) / sizeof(kRanges[0]);

constexpr bool ranges_are_masks() {
  for (const NvKeplerPciRange& r : kRanges) {
    const uint32_t span = static_cast<uint32_t>(r.last - r.first) + 1;
    if ((span & (span - 1)) != 0 || (r.first & (span - 1)) != 0) return false;
  }
  return true;
}
constexpr bool every_id_in_its_range() {
  for (const NvKeplerPciId& id : kNvKeplerPciIds) {
    bool found = false;
    for (const NvKeplerPciRange& r : kRanges) found = found || (id.device >= r.first && id.device <= r.last && id.range == r.range);
    if (!found) return false;
  }
  return true;
}
static_assert(ranges_are_masks(), "every device-ID range must be one aligned power-of-two block");
static_assert(every_id_in_its_range(), "every PciIds row must lie in its die's device-ID range");

struct NvKeplerMatches {
  driver::PciMatch entries[kRangeCount];
  constexpr NvKeplerMatches() : entries{} {
    for (uint32_t i = 0; i < kRangeCount; ++i) {
      entries[i].vendor = kNvKeplerPciVendor;
      entries[i].device = kRanges[i].first;
      entries[i].device_mask = static_cast<uint16_t>(~(kRanges[i].last - kRanges[i].first));
      entries[i].class_code = kPciClassDisplay;
      entries[i].subclass = 0xff;
    }
  }
};
constexpr NvKeplerMatches kMatches{};

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!services.allocator || !services.time || !services.pci || !context.is_pci()) [[unlikely]] return nullptr;
  if (!services.registers && !services.register_spaces) [[unlikely]] return nullptr;
  return UniquePointer<driver::IDriverInstance>::make_as<NvKeplerInstance>(*services.allocator, context);
}

}  // namespace

void register_nv_kepler(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "nv-kepler";
  description.kind = driver::DriverKind::Gpu;
  description.pci = ArrayView<const driver::PciMatch>(kMatches.entries, kRangeCount);
  description.create = &create;
  description.priority = 1;   // over a generic NVIDIA probe for the same IDs
  (void)registry.add(description);
}

}  // namespace hardware::nv_kepler
