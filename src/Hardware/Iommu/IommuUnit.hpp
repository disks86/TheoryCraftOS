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
#include "Hardware/Mmio.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware {

// A request of a device that a unit refused.
struct IommuFault {
  uint16_t requester = 0;
  bool write = false;
  bool request = true;      // false: the unit complains about something else (a table, a command); `reason` says what
  uint8_t reason = 0;       // the unit's own code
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
  [[nodiscard]] virtual bool flush_requester(uint16_t requester) = 0;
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
  bool flush_requester(uint16_t requester) override;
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
  bool flush_requester(uint16_t requester) override;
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

}  // namespace hardware
