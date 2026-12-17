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

#include "Arch/DeviceProtection.hpp"
#include "Arch/AddressMapping.hpp"
#include "BootLog.hpp"
#include "Hardware/Bus/Pci/FirmwareDriverDetach.hpp"
#include "Hardware/Iommu/IommuTopology.hpp"
#include "Kernel/Firmware.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteStream.hpp"

namespace arch {

using bootlog::Entry;
using bootlog::Level;

namespace {
constexpr uint64_t kPage = 4096, kLargestPage = 2u << 20;

bool same(const efi::Guid& a, const efi::Guid& b) {
  bool equal = a.a == b.a && a.b == b.b && a.c == b.c;
  for (int i = 0; i < 8; ++i) equal &= a.d[i] == b.d[i];
  return equal;
}

const efi::DxeServices* dxe_services(const efi::SystemTable* st) {
  for (uint64_t i = 0; i < st->number_of_table_entries; ++i)
    if (same(st->configuration_table[i].vendor_guid, efi::kDxeServicesTableGuid)) return static_cast<const efi::DxeServices*>(st->configuration_table[i].vendor_table);
  return nullptr;
}

// (A range of registers of more than 2 MiB is looked at once in 2 MiB: the firmware maps the configuration space of PCI in one piece.)
bool all_mapped(uint64_t base, uint64_t length) {
  const uint64_t step = length > kLargestPage ? kLargestPage : kPage;
  for (uint64_t offset = 0; offset < length; offset += step)
    if (!cpu_maps(base + offset)) return false;
  return cpu_maps(base + length - 1);
}
}  // namespace

bool FirmwareRegisterMapper::map_registers(uint64_t physical, uint64_t length, hardware::MmioRegion* region) {
  if (length == 0 || length > ~uint64_t{0} - physical || ram_.overlaps_memory(physical, length)) [[unlikely]] return false;
  if (!all_mapped(physical, length)) {
    const efi::DxeServices* dxe = dxe_services(st_);
    if (!dxe) [[unlikely]] return false;
    const uint64_t first = physical & ~(kPage - 1), bytes = ((physical + length + kPage - 1) & ~(kPage - 1)) - first;
    kernel::firmware([&] {
      (void)dxe->add_memory_space(efi::kGcdMemoryTypeRegisters, first, bytes, efi::kMemoryUncached);   // (fails where the firmware knows the range already)
      (void)dxe->set_memory_space_attributes(first, bytes, efi::kMemoryUncached);
    });
    if (!all_mapped(physical, length)) [[unlikely]] return false;
  }
  *region = hardware::MmioRegion(physical, length);
  return true;
}

// The configuration space has to be mapped before the bus looks for functions there.
bool DeviceProtection::find_devices() {
  constexpr uint64_t kFirstEntry = 44;
  const ConstByteView mcfg = acpi_.find("MCFG");
  if (mcfg.size() < kFirstEntry) return false;
  ByteReader entries(mcfg.dropped(kFirstEntry));
  while (entries.remaining() >= 16) {
    const uint64_t base = entries.le64();
    const uint16_t segment = entries.le16();
    const uint8_t first = entries.u8(), last = entries.u8();
    entries.skip(4);
    if (segment != 0) continue;
    hardware::MmioRegion window;
    if (last < first || !mapper_.map_registers(base, (uint64_t{last} - first + 1) << 20, &window)) [[unlikely]] {
      Entry(Level::Warning, "PCI").text("the configuration space at ").hex(base).text(" cannot be reached");
      return false;
    }
    return pci_.initialize();
  }
  return false;
}

// The end of the highest memory, to a GiB.
uint64_t DeviceProtection::memory_end() const {
  constexpr uint64_t kGiB = 1u << 30, kHighest = uint64_t{1} << 18;   // (256 TiB)
  uint64_t low = 0, high = kHighest;
  while (low < high) {
    const uint64_t middle = (low + high) / 2;
    if (ram_.overlaps_memory(middle * kGiB, (kHighest - middle) * kGiB)) low = middle + 1;
    else high = middle;
  }
  return low * kGiB;
}

void DeviceProtection::start() {
#ifdef TCOS_IOMMU
  using Result = hardware::DmaProtection::Result;
  using Kind = hardware::DmaRemappingUnit::Kind;
  hardware::DmaProtection::Machine machine;
  machine.iort = acpi_.find("IORT");
  machine.rimt = acpi_.find("RIMT");
  machine.madt = acpi_.find("APIC");
#if defined(__riscv)
  machine.riscv_unit_in_pci = machine.rimt.empty();
#endif
  if (machine.iort.empty() && machine.rimt.empty() && !machine.riscv_unit_in_pci) {
    Entry(Level::Info, "IOMMU").text("none (the firmware names none)");
    return;
  }
  if (!find_devices()) {
    Entry(Level::Info, "PCI").text("no PCI Express bus");
    return;
  }
  Entry(Level::Ok, "PCI").dec(pci_.device_count()).text(" function(s) on PCI Express");
  List<uint8_t> firmware_driven(allocator_);
  bool noted = true;
  hardware::PciDeviceInfo function;
  for (uint32_t i = 0; pci_.pci_device(i, &function); ++i) noted &= firmware_driven.push_back(hardware::firmware_drives(st_, function.address));
  machine.mapper = &mapper_;
  machine.pci = &pci_;
  machine.pcie = &pci_;
  machine.memory_end = memory_end();
  machine.firmware_driven = firmware_driven.view();
  Result result = noted ? protection_.start(machine) : Result::NoMemory;
  if (result == Result::On && !allocator_.set_device_memory_observer(&protection_)) {   // (a driver that started before this point: a mistake in the order)
    protection_.stop();
    result = Result::Unsupported;
  }
  if (result == Result::On) {
    Entry e(Level::Ok, "IOMMU");
    e.text(protection_.kind() == Kind::RiscV ? "RISC-V, " : "SMMUv3, ").dec(protection_.unit_count()).text(" unit(s): devices reach only their own memory");
    if (protection_.units_left_on()) e.text(" (the firmware had left it on)");
    e.text("; ").dec(protection_.firmware_functions()).text(" function(s) with the firmware's drivers reach all");
  } else if (result == Result::NoUnits) {
    Entry(Level::Info, "IOMMU").text("none for the PCI devices");
  } else if (protection_.old_units() == 0 || result != Result::Unsupported) {
    Entry(Level::Warning, "IOMMU").text("off, devices reach all memory: ")
        .text(result == Result::NoRegisters ? "its registers cannot be reached" : result == Result::Unsupported ? "its tables are of a kind this kernel does not write"
              : result == Result::NoMemory ? "no memory for its tables" : "a unit does not answer, and may stop devices");
  }
  if (protection_.old_units()) Entry(Level::Warning, "IOMMU").dec(protection_.old_units()).text(" SMMUv2 unit(s) are off: there is no driver for them, so their devices reach all memory");
#else
  // The units the tables name are turned off, as the firmware may have left them on. (One that is a PCI function stays as it is.)
  hardware::DmaRemappingUnit units[hardware::kMaxDmaRemappingUnits];
  const uint32_t count = hardware::find_stream_units(acpi_.find("IORT"), acpi_.find("RIMT"), units);
  for (uint32_t i = 0; i < count; ++i) {
    if (units[i].base == 0) continue;
    hardware::MmioRegion window;
    const bool ok = mapper_.map_registers(units[i].base, hardware::kDmaRemappingRegisterBytes, &window) &&
                    hardware::turn_off_dma_remapping(units[i].kind, window) != hardware::DmaRemappingOutcome::Stuck;
    Entry(ok ? Level::Info : Level::Warning, "IOMMU").hex(units[i].base).text(ok ? ": off (this build does not use it)" : ": cannot be turned off");
  }
#endif
}

void DeviceProtection::report_faults() {
  constexpr uint32_t kMostLines = 64, kMostAtOnce = 256;
  hardware::IommuFault fault;
  bool lost = false;
  for (uint32_t i = 0; i < kMostAtOnce && protection_.next_fault(&fault, &lost); ++i) {
    if (++faults_ > kMostLines) continue;
    Entry e(Level::Warning, "IOMMU");
    if (fault.pci) e.text("PCI ").hex(fault.requester >> 8).text(":").hex((fault.requester >> 3) & 31).text(".").dec(fault.requester & 7);
    else e.text("stream ").hex(fault.stream);
    if (fault.request) e.text(fault.write ? " stopped writing to " : " stopped reading ").hex(fault.address).text(", reason ").hex(fault.reason);
    else e.text(": error ").hex(fault.reason);
    if (faults_ == kMostLines) e.text(" (no more of these are shown)");
  }
  if (lost && faults_ < kMostLines) Entry(Level::Warning, "IOMMU").text("stopped more requests than it could note");
  if (protection_.broken() && !said_broken_) {
    said_broken_ = true;
    Entry(Level::Warning, "IOMMU").text("a unit stopped answering: memory that devices had is not used again");
  }
}

}  // namespace arch
