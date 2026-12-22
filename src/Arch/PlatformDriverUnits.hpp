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

// The driver units on the images that find their devices through a devicetree (AArch64, RISC-V): the registry of the units built into the image, what
// they are lent, and the host that starts one for every device the firmware's tree describes. Shared by the two architectures' efi_main.
#pragma once
#include "BootLog.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/FdtPlatformBus.hpp"
#include "Hardware/Driver/FirmwareCall.hpp"
#include "Hardware/Driver/KernelInterruptLines.hpp"
#include "Hardware/Driver/KernelTimeSource.hpp"
#include "Hardware/Platform/RaspberryPi/IdentityRegisterMapper.hpp"
#include "Hardware/RandomAccessMemory/IRandomAccessMemory.hpp"
#include "Utility/UniquePointer.hpp"
#include "uefi.hpp"

namespace arch {

// The driver units (docs/Hardware/DriverArchitecture.md) and what they are lent. Lives as long as efi_main.
struct DriverUnitHandles {
  explicit DriverUnitHandles(allocators::IAllocator& allocator) : platform(allocator) {}
  hardware::driver::DriverRegistry registry;
  hardware::driver::KernelInterruptLines interrupts;
  hardware::driver::KernelTimeSource time;
  hardware::driver::FdtPlatformBus platform;
  hardware::driver::SmcccFirmwareCall firmware_call;   // Arm SMCCC, when the devicetree names a conduit (/psci "method")
  UniquePointer<hardware::IdentityRegisterMapper> mapper;
  UniquePointer<hardware::driver::DriverHost> host;   // declared last: its instances stop before what they were lent goes away
};

// Starts a unit for every device the firmware's devicetree describes that has one (SoC devices: no PCI function, no ACPI device this image reads).
// There is no file system here yet, so units get no firmware source.
inline void driver_units_bringup(DriverUnitHandles& units, efi::SystemTable* st, allocators::IAllocator& allocator, const hardware::IRandomAccessMemory& ram) {
  using bootlog::Entry;
  using bootlog::Level;
  hardware::driver::register_all_units(units.registry);
  units.mapper = UniquePointer<hardware::IdentityRegisterMapper>::make(allocator, ram);
  hardware::driver::DriverServices services;
  services.allocator = &allocator;
  services.registers = units.mapper.get();
  services.time = &units.time;
  services.interrupts = &units.interrupts;
  services.system_table = st;
  units.host = UniquePointer<hardware::driver::DriverHost>::make(allocator, units.registry, services);
  hardware::driver::DriverHost::Started started;
  const ConstByteView tree = hardware::driver::uefi_device_tree(st);
  if (!units.host) [[unlikely]] {
    Entry(Level::Warning, "Driver units").text("out of memory");
    return;
  }
  if (tree.empty()) {
    Entry(Level::Info, "Driver units").text("the firmware gave no devicetree: no platform devices");
  } else if (!units.platform.build(tree)) {
    Entry(Level::Warning, "Driver units").text("the firmware's devicetree could not be read");
  } else {
#if defined(__aarch64__)
    {
      // The conduit PSCI uses is the one every other firmware service of the machine uses.
      const hardware::driver::FdtReader& fdt = units.platform.tree();
      const hardware::driver::FdtNode psci = fdt.find_path("/psci");
      StringView method;
      if (psci.valid() && fdt.read_string(psci, "method", &method)) {
        units.firmware_call.set_conduit(method.equals("smc") ? hardware::driver::FirmwareConduit::Smc
                                        : method.equals("hvc") ? hardware::driver::FirmwareConduit::Hvc : hardware::driver::FirmwareConduit::None);
      }
      if (units.firmware_call.available()) units.host->services().firmware_call = &units.firmware_call;
    }
#endif
    if (units.platform.truncated() != 0) Entry(Level::Info, "Driver units").text("devicetree: ").dec(units.platform.truncated()).text(" items did not fit or could not be decoded");
    started = units.host->start_platform_devices(units.platform);
  }
  Entry(Level::Info, "Driver units").dec(units.registry.count()).text(" registered, ").dec(started.matched).text(" platform devices matched, ").dec(units.host->count()).text(" started");
  for (uint32_t i = 0; i < units.host->count(); ++i) {
    if (hardware::driver::IDriverInstance* instance = units.host->instance(i)) Entry(Level::Info, "Driver unit").text(instance->name()).text(": ").text(instance->status());
  }
}

}  // namespace arch
