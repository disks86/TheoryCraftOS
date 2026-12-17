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
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pcie/IPcieBus.hpp"
#include "Hardware/CentralProcessingUnit/ICentralProcessingUnit.hpp"
#include "Hardware/Iommu/DmaOwnership.hpp"
#include "Hardware/Iommu/DmaRemapping.hpp"
#include "Hardware/Iommu/IommuDeviceTable.hpp"
#include "Hardware/Iommu/IommuPageTable.hpp"
#include "Hardware/Iommu/IommuUnit.hpp"
#include "Hardware/RegisterMapper.hpp"
#include "ObjectContainer/List.hpp"
#include "Synchronization/SpinLock.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware {

// Keeps devices out of memory that is not theirs, with the machine's IOMMU (AMD-Vi or VT-d): a broken or hostile device, or a driver that programs a wrong
// address, gets an error instead of the kernel's memory. docs/Iommu.md has the whole picture.
//
// An address means the same for a device as for the CPU (drivers hand out physical addresses), but a device reaches only
//  - memory from IAllocator::allocate_dma() and allocate_device(), from the moment it is allocated until it is freed, and
//  - what the firmware's tables reserve for devices.
// A function that the firmware's driver runs reaches everything until a driver of ours claims it (IDmaOwnership).
//
// claim(), release(), grant() and revoke() may be called from any context; the rest from the boot thread.
class DmaProtection final : public allocators::IDeviceMemoryObserver, public IDmaOwnership {
 public:
  enum class Result : uint8_t {
    NoUnits,        // the machine has no IOMMU, or its firmware does not tell
    On,
    NoRegisters,    // a unit's registers cannot be reached
    Unsupported,    // the units have no table format in common
    NoMemory,
    Stuck,          // a unit does not do what it is told
  };

  struct Machine {
    ConstByteView ivrs, dmar;                    // the ACPI tables, empty if there are none
    IRegisterMapper* mapper = nullptr;
    const IPciBus* pci = nullptr;
    const IPcieBus* pcie = nullptr;              // the same bus, if it is PCI Express (nullptr otherwise)
    uint64_t memory_end = 0;                     // the end of the highest memory
    ConstByteView firmware_driven;               // one byte a PCI device in the order of `pci`: not 0 if a firmware driver has it
  };

  DmaProtection(allocators::IAllocator& allocator, const ICentralProcessingUnit& cpu);
  ~DmaProtection();

  // Before any driver has memory for a device. After anything but On the units are off (those that can be reached) and devices reach everything.
  // The caller then gives this to Allocator::set_device_memory_observer().
  [[nodiscard]] Result start(const Machine& machine);
  // Ends the protection, for the firmware that gets the machine back. Nobody may call grant() and revoke() any more.
  void stop();

  bool on() const { return on_; }
  uint32_t unit_count() const { return static_cast<uint32_t>(units_.count()); }
  DmaRemappingUnit::Kind kind() const { return kind_; }
  uint32_t units_left_on() const { return left_on_; }        // units the firmware had translating
  uint32_t firmware_functions() const;                       // PCI functions that reach everything
  DmaAccess access(PciAddress function) const;
  bool reachable(uint64_t address) const;                    // by a device with DmaAccess::DeviceMemory

  // Takes the next refused request from the units. `lost`: there were more than they could note.
  bool next_fault(IommuFault* fault, bool* lost);
  // A unit stopped answering: memory of devices is not used again from then on, since nothing keeps them out of it for certain.
  bool broken() const { return __atomic_load_n(&broken_, __ATOMIC_RELAXED); }

  void claim(PciAddress function) override;
  void release(PciAddress function) override;
  bool grant(uint64_t base, uint64_t bytes) override;
  bool revoke(uint64_t base, uint64_t bytes) override;

 private:
  struct Range { uint64_t base, bytes; };
  struct Alias { uint16_t first, last, alias; };
  static constexpr uint32_t kMostRequesters = 4;
  struct Requesters { uint16_t id[kMostRequesters]; uint32_t count; };
  class Tables;   // collects what the ACPI tables say

  Result set_up(const Machine& machine, ArrayView<const DmaRemappingUnit> found);
  Result map_into(IommuPageTable& table, uint64_t base, uint64_t bytes);
  Requesters requesters(PciAddress function) const;
  bool firmware_has(uint16_t requester) const;
  // With lock_ held, so `spares` is the memory it may use (kMostRequesters pages, or none where nothing can need one): asking the allocator here could
  // bring it back into revoke().
  void update(PciAddress function, ArrayView<ArrayView<uint64_t>> spares);
  void set_up_paths(const IPcieBus& pcie) const;
  void drop();

  allocators::IAllocator& allocator_;
  mutable SpinLock lock_;                      // the tables, the units, firmware_
  IommuPageTable device_memory_, everything_;
  IommuDeviceTable devices_;
  List<UniquePointer<IIommuUnit>> units_;
  List<PciAddress> firmware_;                  // functions that the firmware's drivers run
  List<Range> reserved_;
  List<Alias> aliases_;
  const IPciBus* pci_ = nullptr;
  const IPcieBus* pcie_ = nullptr;
  DmaRemappingUnit::Kind kind_ = DmaRemappingUnit::Kind::AmdVi;
  uint32_t left_on_ = 0;
  bool on_ = false, broken_ = false;
};

}  // namespace hardware
