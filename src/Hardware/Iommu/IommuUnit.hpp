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
#include "Hardware/Iommu/DmaRemapping.hpp"
#include "Hardware/Iommu/IommuPageTable.hpp"
#include "Hardware/Iommu/IommuStreamTable.hpp"
#include "Hardware/Mmio.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware {

// A request of a device that a unit refused.
struct IommuFault {
  uint32_t stream = 0;      // what the unit calls the device; AMD-Vi, VT-d: the requester id
  uint16_t requester = 0;   // PCI (DmaProtection finds it, where the stream is something else)
  bool pci = true;          // false: no PCI function of the kernel's is known by that stream
  bool write = false;
  bool request = true;      // false: the unit complains about something else (a table, a command); `reason` says what
  uint16_t reason = 0;      // the unit's own code
  uint64_t address = 0;
};

// One IOMMU: it is given the tables, keeps them cached, and is told what changed in them. Not synchronized. Every call that waits for the unit gives up
// after about a second; then the unit is broken() and later calls fail at once.
class IIommuUnit {
 public:
  // Takes the unit over from the firmware and translates with the device table at `device_table`. False: it is off, or stuck.
  [[nodiscard]] virtual bool start(uint64_t device_table, allocators::IAllocator& allocator) = 0;
  // Ends the translation and gives the queues back.
  virtual void stop() = 0;
  // After these returned true the unit uses nothing it remembered about a requester, or about pages of a domain, and what it did with them is done.
  [[nodiscard]] virtual bool flush_requester(uint32_t requester) = 0;   // (ARM, RISC-V: a stream)
  [[nodiscard]] virtual bool flush_pages(uint16_t domain, uint64_t base, uint64_t bytes) = 0;
  // Pages that were not mapped before are now. Most units need nothing for it.
  [[nodiscard]] virtual bool pages_added(uint16_t domain, uint64_t base, uint64_t bytes) = 0;
  // The next refused request, oldest first. `lost` is set when the unit had no room to note them all.
  virtual bool next_fault(IommuFault* fault, bool* lost) = 0;
  virtual bool broken() const = 0;

 protected:
  ~IIommuUnit() = default;
};

// AMD-Vi (AMD I/O Virtualization Technology specification, 48882): a command buffer and an event log in memory.
class AmdViUnit final : public IIommuUnit {
 public:
  static constexpr uint64_t kRegisterBytes = 0x4000;
  AmdViUnit(const DmaRemappingUnit& unit, const MmioRegion& registers) : unit_(unit), registers_(registers) {}

  bool start(uint64_t device_table, allocators::IAllocator& allocator) override;
  void stop() override;
  bool flush_requester(uint32_t requester) override;
  bool flush_pages(uint16_t domain, uint64_t base, uint64_t bytes) override;
  bool pages_added(uint16_t domain, uint64_t base, uint64_t bytes) override { return flush_pages(domain, base, bytes); }   // (it may cache missing ones)
  bool next_fault(IommuFault* fault, bool* lost) override;
  bool broken() const override { return broken_; }

 private:
  bool command(uint32_t w0, uint32_t w1, uint64_t w23);
  bool wait();        // for the commands so far
  bool flush_all();
  bool fail();

  DmaRemappingUnit unit_;
  MmioRegion registers_;
  allocators::IAllocator* allocator_ = nullptr;
  ArrayView<uint32_t> commands_, events_;
  ArrayView<uint64_t> done_;       // where the unit writes `sequence_`
  uint64_t sequence_ = 0;
  uint32_t tail_ = 0;
  bool broken_ = false;
};

// VT-d (Intel Virtualization Technology for Directed I/O) with second-level tables: the invalidation queue, or the registers of units without one.
class VtdUnit final : public IIommuUnit {
 public:
  struct Capabilities {
    uint8_t widths = 0;                 // bit 1: 3 levels, bit 2: 4 levels
    bool large_pages = false, coherent = false, queue = false, pass_through = false;
    uint64_t register_bytes = 0;        // how long the window has to be
  };
  // `registers`: at least kDmaRemappingRegisterBytes.
  static Capabilities capabilities(const MmioRegion& registers);

  VtdUnit(const MmioRegion& registers, bool coherent) : registers_(registers), coherent_(coherent) {}

  bool start(uint64_t device_table, allocators::IAllocator& allocator) override;
  void stop() override;
  bool flush_requester(uint32_t requester) override;
  bool flush_pages(uint16_t domain, uint64_t base, uint64_t bytes) override;
  bool pages_added(uint16_t domain, uint64_t base, uint64_t bytes) override;
  bool next_fault(IommuFault* fault, bool* lost) override;
  bool broken() const override { return broken_; }

 private:
  bool global_command(uint32_t bit, bool on);
  bool queue_command(uint64_t low, uint64_t high);
  bool flush_contexts();
  bool flush_translations(uint64_t kind, uint16_t domain, uint64_t address_and_order);
  bool flush_write_buffer();
  bool fail();

  MmioRegion registers_;
  bool coherent_;
  allocators::IAllocator* allocator_ = nullptr;
  uint64_t capability_ = 0, extended_ = 0;
  ArrayView<uint64_t> queue_;
  ArrayView<uint32_t> done_;
  uint32_t sequence_ = 0, tail_ = 0, next_record_ = 0;
  bool queued_ = false, broken_ = false;
};

// ARM SMMUv3 (System Memory Management Unit architecture, IHI 0070): the Non-secure programming interface, a command and an event queue in memory.
// Nothing interrupts; the queues are looked at.
class SmmuV3Unit final : public IIommuUnit {
 public:
  static constexpr uint64_t kRegisterBytes = 0x20000, kOnePageBytes = 0x10000;   // the second: DmaRemappingUnit::kOnePage
  // Reasons of faults that are not requests start here; the bits of SMMU_GERROR follow.
  static constexpr uint16_t kGlobalError = 0x100;
  struct Capabilities {
    bool usable = false;                // it has what any use here needs: AArch64 tables with 4 KiB pages in little endian, tables and queues that can be moved
    bool stage1 = false, stage2 = false, coherent = false, two_levels = false;
    uint8_t id_bits = 0, physical_bits = 0;
    IommuStreamFormat::Stalls stalls = IommuStreamFormat::Stalls::Optional;
  };
  static Capabilities capabilities(const DmaRemappingUnit& unit, const MmioRegion& registers);

  // `streams` must outlive this, and is what start() gets the address of.
  SmmuV3Unit(const DmaRemappingUnit& unit, const MmioRegion& registers, const IommuStreamTable& streams) : unit_(unit), registers_(registers), streams_(streams) {}

  bool start(uint64_t stream_table, allocators::IAllocator& allocator) override;
  void stop() override;
  bool flush_requester(uint32_t stream) override;
  bool flush_pages(uint16_t domain, uint64_t base, uint64_t bytes) override;
  bool pages_added(uint16_t, uint64_t, uint64_t) override { return !broken_; }   // (the architecture does not let a unit remember that something was missing)
  bool next_fault(IommuFault* fault, bool* lost) override;
  bool broken() const override { return broken_; }

 private:
  void command(uint64_t low, uint64_t high);   // into the queue; wait() hands it over
  bool wait();
  bool set_control(uint32_t value);
  bool fail();
  uint64_t event_registers() const { return (unit_.flags & DmaRemappingUnit::kOnePage) ? 0 : 0x10000; }

  DmaRemappingUnit unit_;
  MmioRegion registers_;
  const IommuStreamTable& streams_;
  allocators::IAllocator* allocator_ = nullptr;
  ArrayView<uint64_t> commands_, events_;
  uint32_t command_bits_ = 0, event_bits_ = 0;   // lengths of the queues, powers of two
  uint32_t tail_ = 0, head_ = 0;                 // with the bit above the index that tells full from empty
  bool broken_ = false;
};

// RISC-V IOMMU (RISC-V IOMMU Architecture Specification 1.0): a command and a fault queue in memory. Nothing interrupts; the queues are looked at.
class RiscvIommuUnit final : public IIommuUnit {
 public:
  static constexpr uint64_t kRegisterBytes = 0x1000;
  struct Capabilities {
    bool usable = false;                               // a version this driver knows
    bool first39 = false, first48 = false, second39 = false, second48 = false;   // the page tables of either stage
    bool long_contexts = false;
    uint8_t physical_bits = 0;
  };
  static Capabilities capabilities(const MmioRegion& registers);

  RiscvIommuUnit(const MmioRegion& registers, const IommuStreamTable& directory) : registers_(registers), directory_(directory) {}

  // (The address it is given is not used: the directory has one for each number of levels, and the unit takes what it supports.)
  bool start(uint64_t directory, allocators::IAllocator& allocator) override;
  void stop() override;
  bool flush_requester(uint32_t device) override;
  bool flush_pages(uint16_t domain, uint64_t base, uint64_t bytes) override;
  bool pages_added(uint16_t domain, uint64_t base, uint64_t bytes) override { return flush_pages(domain, base, bytes); }   // (it may remember what was missing)
  bool next_fault(IommuFault* fault, bool* lost) override;
  bool broken() const override { return broken_; }
  bool unsupported() const { return unsupported_; }    // start() failed since it takes no directory that reaches every device

 private:
  void command(uint64_t low, uint64_t high);           // into the queue; wait() hands it over
  bool wait();
  bool switch_queue(uint64_t control, bool on);
  bool use_directory();
  bool second_stage() const { return directory_.format().pages.wide_root; }
  void flush_all_pages();
  bool fail();

  MmioRegion registers_;
  const IommuStreamTable& directory_;
  allocators::IAllocator* allocator_ = nullptr;
  ArrayView<uint64_t> commands_, faults_;
  uint32_t tail_ = 0;
  bool broken_ = false, unsupported_ = false;
};

}  // namespace hardware
