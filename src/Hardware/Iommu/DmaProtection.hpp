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
#include "Hardware/Iommu/IommuStreamTable.hpp"
#include "Hardware/Iommu/IommuTopology.hpp"
#include "Hardware/Iommu/IommuUnit.hpp"
#include "Hardware/RegisterMapper.hpp"
#include "ObjectContainer/List.hpp"
#include "Synchronization/SpinLock.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware {

// Keeps devices out of memory that is not theirs, with the machine's IOMMU (AMD-Vi, VT-d, ARM SMMUv3, RISC-V): a broken or hostile device, or a driver that programs a wrong
// address, gets an error instead of the kernel's memory. docs/Iommu.md has the whole picture.
//
// An address means the same for a device as for the CPU (drivers hand out physical addresses), but a device reaches only
//  - memory from IAllocator::allocate_dma() and allocate_device(), from the moment it is allocated until it is freed, and
//  - what the firmware's tables reserve for devices.
// A function that the firmware's driver runs reaches everything until a driver of ours claims it (IDmaOwnership).
//
// On ARM and RISC-V the units know devices by numbers of their own, and the interrupt messages of devices go through them too, so their target is mapped as
// well. Devices outside PCI segment 0, which this kernel does not see, reach everything there.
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
    ConstByteView ivrs, dmar;                    // the ACPI tables, empty if there are none: x86,
    ConstByteView iort, rimt, madt;              // ARM and RISC-V
    bool riscv_unit_in_pci = false;              // RISC-V without a RIMT: look for a unit among the PCI functions, which then has all the others behind it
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
  uint32_t old_units() const { return old_units_; }          // SMMUv2, which are only turned off: what is behind them reaches everything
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
  struct Range { uint64_t base, bytes; IommuMemory memory; };
  struct Alias { uint16_t first, last, alias; };
  static constexpr uint32_t kMostRequesters = 4;
  struct Requesters { uint16_t id[kMostRequesters]; uint32_t count; };
  class Tables;   // collects what the ACPI tables say
  class Streams;
  struct StreamUnit {                          // ARM, RISC-V: one of units_, at the same index
    DmaRemappingUnit unit;
    MmioRegion window;
    UniquePointer<IommuStreamTable> table;
  };

  static bool uses_streams(DmaRemappingUnit::Kind kind) { return kind != DmaRemappingUnit::Kind::AmdVi && kind != DmaRemappingUnit::Kind::VtD; }
  static uint32_t find_units(const Machine& machine, ArrayView<DmaRemappingUnit> out);
  Result set_up(const Machine& machine, ArrayView<const DmaRemappingUnit> found);
  Result set_up_tables(const Machine& machine, ArrayView<const DmaRemappingUnit> found);          // x86
  Result set_up_stream_tables(const Machine& machine, ArrayView<const DmaRemappingUnit> found);   // ARM, RISC-V
  Result choose_arm_format(IommuStreamFormat& format, ArrayView<IommuStreamFormat> formats);
  Result choose_riscv_format(uint64_t memory_end, IommuStreamFormat& format, ArrayView<IommuStreamFormat> formats);
  Result map_into(IommuPageTable& table, uint64_t base, uint64_t bytes, IommuMemory memory = IommuMemory::Ordinary);
  // What the tables say about a PCI requester id, and changing it. One whose requests go through no unit reaches everything, whatever is asked for.
  const IommuRoute* route_of(uint16_t requester) const;
  DmaAccess access_of(uint16_t requester) const;
  bool set_access(uint16_t requester, DmaAccess access, ArrayView<uint64_t>* spare);
  ArrayView<uint64_t> allocate_spare() const;                // empty where set_access() never needs one
  void flush(uint16_t requester);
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
  List<StreamUnit> streams_;
  List<IommuRoute> routes_;                    // `unit` is an index in streams_
  const IPciBus* pci_ = nullptr;
  const IPcieBus* pcie_ = nullptr;
  DmaRemappingUnit::Kind kind_ = DmaRemappingUnit::Kind::AmdVi;
  uint32_t left_on_ = 0, old_units_ = 0;
  bool on_ = false, broken_ = false;
};

}  // namespace hardware
