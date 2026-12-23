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

// register_nv_turing(): every NVIDIA display-class function (vendor 0x10de, class 0x03, any subclass: GA100 and GH100 boards are 3D
// controllers, 0x0302). The chip is chosen by BOOT_42 in start() (1.2), not by device ID: start() refuses an older or unknown chip and
// leaves the function as it was, so the host offers it to the next unit (the older families' units match their own ID ranges with a
// higher priority).
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringRegistration.hpp"

namespace hardware::nv_turing {

namespace {

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!services.allocator || !services.time || !services.pci || !context.is_pci()) [[unlikely]] return nullptr;
  if (!services.registers && !services.register_spaces) [[unlikely]] return nullptr;
  return UniquePointer<driver::IDriverInstance>::make_as<NvTuringInstance>(*services.allocator, context);
}

constexpr driver::PciMatch kMatches[] = {{kNvTuringVendor, 0x0000, 0x0000, 0x03, 0xff}};

}  // namespace

void register_nv_turing(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "nv-turing";
  description.kind = driver::DriverKind::Gpu;
  description.pci = kMatches;
  description.create = &create;
  description.priority = 0;
  (void)registry.add(description);
}

}  // namespace hardware::nv_turing
