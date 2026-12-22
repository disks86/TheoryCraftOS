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

// The platform devices of a machine described by a flattened device tree: every node with a "compatible" property, read once into PlatformDevice records.
// After build() the bus is only read, from any thread.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/Fdt.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "ObjectContainer/List.hpp"
#include "uefi.hpp"

namespace hardware::driver {

class FdtPlatformBus final : public IPlatformBus {
 public:
  explicit FdtPlatformBus(allocators::IAllocator& allocator) : devices_(allocator) {}

  // Reads the tree. `blob` must stay where it is for as long as the bus is used (property() hands out views into it). False if the blob is not a
  // well formed tree or memory ran out; the bus is then empty.
  [[nodiscard]] bool build(ConstByteView blob);
  // How many items did not fit a record's fixed arrays, or could not be decoded (a reference to a provider that is missing or gives no cell count, an
  // interrupt behind an interrupt nexus, a reg that does not translate to a CPU address), and were left out. 0: every record is complete.
  uint32_t truncated() const { return truncated_; }
  const FdtReader& tree() const { return tree_; }

  uint32_t device_count() const override { return static_cast<uint32_t>(devices_.count()); }
  const PlatformDevice* device(uint32_t index) const override { return devices_.get(index); }
  const PlatformDevice* by_phandle(uint32_t phandle) const override;
  [[nodiscard]] bool property(const PlatformDevice& device, StringView name, ConstByteView* out) const override;

 private:
  void describe(FdtNode node, PlatformDevice& device);
  void add_references(FdtNode node, PlatformDevice& device, PlatformReferenceKind kind, StringView list, StringView names, StringView cells_property);
  void add_supplies(FdtNode node, PlatformDevice& device);

  FdtReader tree_;
  List<PlatformDevice> devices_;
  uint32_t truncated_ = 0;
};

// The device tree the UEFI firmware publishes in its configuration table (EFI_DTB_TABLE_GUID, b1b621d5-f19c-41a5-830b-d9152c69aae0), as long as its header
// says it is; empty when the firmware has none (an ACPI machine) or the header is not a device tree's. The memory is the firmware's and stays put.
ConstByteView uefi_device_tree(const efi::SystemTable* system_table);

}  // namespace hardware::driver
