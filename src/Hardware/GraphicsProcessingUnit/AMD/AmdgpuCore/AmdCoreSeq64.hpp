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

// The seq64 area (docs/Hardware/AMD/AmdgpuCore.md 9.10, 10.11): one 2 MiB buffer of 64-bit fence slots for the user queues of every
// process. The device keeps it in GTT (kernel CPU mapping and GART address); every process VM maps it read-only at the same reserved
// address (ReservedVa::seq64_start), so a slot has one virtual address in all processes. The CP writes a user queue's read pointer
// to its slot; the kernel only zeroes a slot when it hands it out.
//
// Slots are handed out lowest first from an atomic bitmap (lock-free, any thread).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreVm.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_core {

class AmdCoreSeq64 {
 public:
  static constexpr uint64_t kBytes = 2ull << 20;                         // ReservedVa::seq64_bytes
  static constexpr uint32_t kSlots = static_cast<uint32_t>(kBytes / 8);   // 262144
  static constexpr uint32_t kPages = static_cast<uint32_t>(kBytes >> 12);

  struct Slot {
    uint32_t index = 0;
    uint64_t va = 0;            // in every process VM
    uint64_t gpu_address = 0;   // the GART address (what the MQD's fence address holds)
  };

  // `cpu` is the kernel mapping of the buffer (at least kSlots words), `gpu_address` its GART address, `physical` its first page's bus
  // address (the buffer is physically contiguous), `va` the reserved address in the process VMs. Not valid when the mapping is short
  // or an address is not page aligned.
  AmdCoreSeq64(ArrayView<uint64_t> cpu, uint64_t gpu_address, uint64_t physical, uint64_t va);
  AmdCoreSeq64(const AmdCoreSeq64&) = delete;
  AmdCoreSeq64& operator=(const AmdCoreSeq64&) = delete;

  bool valid() const { return valid_; }
  // The lowest free slot, zeroed; absent when every slot is taken (ENOSPC) or the area is not valid.
  [[nodiscard]] Optional<Slot> allocate();
  // Gives a slot back; an index that is not allocated is ignored.
  void free(uint32_t index);
  uint32_t used() const;
  // The value the CP last wrote (acquire). 0 for an index out of range.
  uint64_t read(uint32_t index) const;
  // The slot's addresses (for a slot index below kSlots).
  uint64_t va_of(uint32_t index) const { return va_ + 8ull * index; }
  uint64_t gpu_address_of(uint32_t index) const { return gpu_ + 8ull * index; }

  // Maps the area into a process VM at its reserved address with `flags` (read-only user PTE flags: VALID | READABLE and the
  // caching bits of user_pte_flags; WRITEABLE is refused). unmap_from() takes it out again.
  [[nodiscard]] VmError map_into(AmdCoreVm& vm, uint64_t flags) const;
  [[nodiscard]] bool unmap_from(AmdCoreVm& vm) const;

 private:
  ArrayView<uint64_t> cpu_;
  uint64_t gpu_ = 0, physical_ = 0, va_ = 0;
  bool valid_ = false;
  uint64_t bitmap_[kSlots / 64] = {};
};

}  // namespace hardware::amd_core
