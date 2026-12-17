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

#pragma once
#include "Allocators/Allocator.hpp"
#include "Hardware/Acpi/AcpiTables.hpp"
#include "Hardware/Bus/Pcie/EcamPcieBus.hpp"
#include "Hardware/CentralProcessingUnit/ICentralProcessingUnit.hpp"
#include "Hardware/Iommu/DmaProtection.hpp"
#include "Hardware/RandomAccessMemory/IRandomAccessMemory.hpp"
#include "Hardware/RegisterMapper.hpp"
#include "uefi.hpp"

namespace arch {

// Registers at their physical address, as the firmware maps them. Where it left some out it is asked to map them.
class FirmwareRegisterMapper final : public hardware::IRegisterMapper {
 public:
  FirmwareRegisterMapper(efi::SystemTable* st, const hardware::IRandomAccessMemory& ram) : st_(st), ram_(ram) {}
  bool map_registers(uint64_t physical, uint64_t length, hardware::MmioRegion* region) override;

 private:
  efi::SystemTable* st_;
  const hardware::IRandomAccessMemory& ram_;
};

// The PCI Express bus of the AArch64 and RISC-V images, and the IOMMU that keeps its devices in the memory that is meant for them (docs/Iommu.md). The
// objects stay where they are for as long as the machine runs.
class DeviceProtection {
 public:
  DeviceProtection(efi::SystemTable* st, const hardware::AcpiTables& acpi, const hardware::IRandomAccessMemory& ram, allocators::Allocator& allocator,
                   const hardware::ICentralProcessingUnit& cpu)
      : st_(st), acpi_(acpi), ram_(ram), allocator_(allocator), mapper_(st, ram), pci_(acpi, allocator), protection_(allocator, cpu) {}

  // Before any driver gives a device an address. Says in the boot log what came of it.
  void start();
  // What the units refused since the last call, a line each; a device that goes on and on gets its first ones only.
  void report_faults();
  // The build option TCOS_IOMMU_CHECK: tries it with QEMU's "edu" device (-device edu,dma_mask=0xffffffff). Needs threads. In DeviceProtectionCheck.cpp.
  void check();

 private:
  bool find_devices();
  uint64_t memory_end() const;

  efi::SystemTable* st_;
  const hardware::AcpiTables& acpi_;
  const hardware::IRandomAccessMemory& ram_;
  allocators::Allocator& allocator_;
  FirmwareRegisterMapper mapper_;
  hardware::EcamPcieBus pci_;
  hardware::DmaProtection protection_;
  uint32_t faults_ = 0;
  bool said_broken_ = false;
};

}  // namespace arch
