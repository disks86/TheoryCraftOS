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
#include "Hardware/Iommu/IommuPageTable.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware {

// What a device's requests go through.
enum class DmaAccess : uint8_t {
  DeviceMemory,   // the kernel's table: memory from allocate_dma() and allocate_device(), and what the firmware reserved
  Everything,     // all of memory, for a device that the firmware's own driver runs
};

// The numbers the units keep the cached translations of the two apart by (0 is not allowed where a unit caches missing entries).
constexpr uint16_t kIommuDomainDeviceMemory = 1, kIommuDomainEverything = 2;

// The table in which a unit looks up a requester id (bus << 8 | device << 3 | function): AMD-Vi's device table, VT-d's root and context tables. Every id
// is in it, so a device that is plugged in later gets DeviceMemory. All units of the machine share one. Not synchronized.
class IommuDeviceTable {
 public:
  // `everything`: the table that maps all memory, for a VT-d without pass-through; not ready() when the units pass requests through themselves.
  [[nodiscard]] bool initialize(allocators::IAllocator& allocator, IommuPageFormat format, const IommuPageTable& device_memory,
                                const IommuPageTable& everything);
  void shutdown();

  uint64_t root() const;   // the physical address a unit is given
  // False: no memory for it, and nothing changed. The units' caches have to be flushed afterwards.
  [[nodiscard]] bool set(uint16_t requester, DmaAccess access);
  // The same without asking the allocator, for a caller with a lock: if a page is needed, `spare` (from allocate_spare()) is used and emptied.
  [[nodiscard]] bool set(uint16_t requester, DmaAccess access, ArrayView<uint64_t>* spare);
  static ArrayView<uint64_t> allocate_spare(allocators::IAllocator& allocator);
  DmaAccess access(uint16_t requester) const;
  // AMD-Vi: which special messages devices may send (IDmaRemappingVisitor::device_settings). Before the units are started.
  void set_message_settings(uint16_t first, uint16_t last, uint8_t settings);

  static constexpr uint64_t kAmdBytes = 2u << 20;   // 65536 entries of 32 bytes

 private:
  bool amd() const { return format_.entries == IommuPageFormat::Entries::AmdVi; }
  void write_context(ArrayView<uint64_t> entry, DmaAccess access) const;

  allocators::IAllocator* allocator_ = nullptr;
  IommuPageFormat format_;
  uint64_t device_memory_ = 0, everything_ = 0;   // the roots of the two page tables
  ArrayView<uint64_t> table_;                     // AMD-Vi: the device table; VT-d: the root table, two words a bus
  ArrayView<uint64_t> shared_;                    // VT-d: the context table of every bus whose devices all have DeviceMemory
};

}  // namespace hardware
