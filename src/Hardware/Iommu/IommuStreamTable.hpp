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
#include "Hardware/Iommu/IommuDeviceTable.hpp"
#include "Hardware/Iommu/IommuPageTable.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware {

// What a unit's table of streams has to look like.
struct IommuStreamFormat {
  enum class Stalls : uint8_t {   // ARM: may the unit hold a refused request until software decides?
    Optional,   // only where the table asks for it (it does not)
    Never,
    Always,     // it does so for every one: SmmuV3Unit ends them
  };
  IommuPageFormat pages;
  uint32_t last_stream = 0;       // the highest that a device of the machine has behind this unit
  uint8_t id_bits = 16;           // how long the ids are that the unit takes
  uint8_t physical_bits = 48;     // ARM: how long the addresses are that it puts out
  bool two_levels = true;         // ARM: it reads a table in two levels
  bool long_contexts = false;     // RISC-V: a device context has 64 bytes instead of 32
  Stalls stalls = Stalls::Optional;
};

// The table in which an ARM SMMUv3 looks up a stream id, or a RISC-V IOMMU a device id: the stream table, the device directory. Each unit has its own,
// since the units number devices on their own. Every id that the table covers has an entry, so a device that is plugged in later gets DeviceMemory; a
// request with a higher id is refused. Not synchronized.
//
// The ids come in runs of 64 to 256, a "leaf" each. Runs in which every id has the same access share one leaf until one of them changes.
class IommuStreamTable {
 public:
  // Can a table be made that covers every device? (False: their ids are too high for a table of sensible size.)
  static bool covers_devices(const IommuStreamFormat& format);
  // False: no memory, or !covers_devices().
  [[nodiscard]] bool initialize(allocators::IAllocator& allocator, IommuStreamFormat format, const IommuPageTable& device_memory);
  void shutdown();

  // What a unit is given. ARM: the table's physical address. RISC-V: that of the directory with so many levels, or 0 if those do not reach every device.
  uint64_t root() const { return root(0); }
  uint64_t root(uint32_t levels) const;
  uint8_t id_bits() const { return bits_; }                 // ids below 1 << id_bits() are covered
  bool two_levels() const { return linear_.empty(); }       // ARM
  const IommuStreamFormat& format() const { return format_; }
  static constexpr uint32_t kArmLeafBits = 8;

  bool covers(uint32_t stream) const { return (stream >> bits_) == 0; }
  DmaAccess access(uint32_t stream) const;                  // (DeviceMemory for one that is not covered: it reaches nothing)
  // Before the unit is started. Ids that are not covered are passed over. False: no memory.
  [[nodiscard]] bool set_range(uint32_t first, uint32_t last, DmaAccess access);
  // Never asks the allocator: if a leaf is needed, `spare` (from allocate_spare()) is used and emptied. False: it was needed and not there, or the id is not
  // covered; nothing changed. The unit's caches have to be flushed afterwards.
  [[nodiscard]] bool set(uint32_t stream, DmaAccess access, ArrayView<uint64_t>* spare);
  static ArrayView<uint64_t> allocate_spare(allocators::IAllocator& allocator, bool arm);

 private:
  struct Shape { uint32_t bits; bool linear, possible; };
  static Shape shape_for(const IommuStreamFormat& format);
  bool arm() const { return format_.pages.entries != IommuPageFormat::Entries::RiscV; }
  uint32_t leaf_bits() const { return arm() ? kArmLeafBits : format_.long_contexts ? 6 : 7; }
  uint32_t entry_words() const { return arm() || format_.long_contexts ? 8 : 4; }
  uint32_t leaf_words() const { return entry_words() << leaf_bits(); }
  uint32_t switch_word() const;                             // the word of an entry that the access is in
  uint64_t switch_value(DmaAccess access) const { return entry_[access == DmaAccess::Everything][switch_word()]; }
  uint64_t link(ArrayView<uint64_t> leaf) const;
  ArrayView<uint64_t> leaf_of(uint32_t slot) const;
  void fill_leaf(ArrayView<uint64_t> leaf, DmaAccess access) const;
  bool build_entries(uint64_t device_memory);

  allocators::IAllocator* allocator_ = nullptr;
  IommuStreamFormat format_;
  uint8_t bits_ = 0;
  uint64_t entry_[2][8] = {};                               // an entry with DeviceMemory, one with Everything
  ArrayView<uint64_t> slots_;                               // one a leaf: ARM's first level, the lowest directory of RISC-V
  ArrayView<uint64_t> top_;                                 // RISC-V: the directory above, for units with three levels
  ArrayView<uint64_t> shared_[2];                           // the leaves of runs with one access
  ArrayView<uint64_t> linear_;                              // ARM, a unit without two levels: all leaves in one piece, no slots
  ArrayView<uint64_t> context_;                             // ARM stage 1: the context descriptor, which names the page table
};

}  // namespace hardware
