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

// RAMHT, the object hash table of NV04 to the NV50 family (docs/Hardware/Nvidia/MemoryAndFifo.md 9.8): the hash, the context word of each
// generation, insertion with linear probing inside the hardware's search depth, lookup and removal, and the 0x002210 configuration value.
//
// The table lives in instance memory (a view the caller lends); which slots are taken is kept in a bitmap beside it, because the document
// says nothing marks an empty slot in the table itself. Not locked: the owner serializes (one table per device before NV50, per channel on
// the NV50 family).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_memfifo {

inline constexpr uint32_t kNvmfRamhtSoftwareInstance = 0x40;   // placeholder instance of an object without one (a software class)
inline constexpr uint32_t kNvmfRamhtMaxEntries = 4096;          // the 32 KiB table, the largest 0x002210 [17:16] describes

enum class NvMemFifoRamhtStatus : uint8_t { Ok, Exists, Full, BadArgument, NotInitialized };

class NvMemFifoRamht {
 public:
  // `table` is the RAMHT in instance memory: 4, 8, 16 or 32 KiB (512 to 4096 entries). It is zeroed. False for a chip without RAMHT
  // (GF100+) or a bad size.
  [[nodiscard]] bool initialize(const NvMemFifoChip& chip, ByteView table);

  uint32_t bits() const { return bits_; }
  uint32_t entries() const { return 1u << bits_; }
  // Entries the hardware searches from the hash slot: 16 on NV04-NV4x ("search 128" bytes), the whole table on the NV50 family.
  uint32_t search_entries() const { return search_; }

  // The slot index of a (channel, handle) pair: the document's hash (byte offset = index x 8), folded into the table (status file).
  uint32_t hash(uint32_t channel, uint32_t handle) const;
  // The context word for an object of `engine` at `instance` (16-byte aligned); empty when a field does not fit the generation's layout.
  [[nodiscard]] Optional<uint32_t> context(uint32_t channel, uint32_t engine, uint32_t instance) const;

  // Adds (channel, handle). An empty `instance` gives the software placeholder. Full: no free slot within the search depth.
  [[nodiscard]] NvMemFifoRamhtStatus insert(uint32_t channel, uint32_t handle, uint32_t engine, Optional<uint32_t> instance);
  // The context word stored for (channel, handle).
  [[nodiscard]] Optional<uint32_t> lookup(uint32_t channel, uint32_t handle) const;
  [[nodiscard]] bool remove(uint32_t channel, uint32_t handle);
  uint32_t count() const { return count_; }

  // 0x002210 for a NV04-NV4x table at PRAMIN offset `offset` (7.2): search 128 | (log2(entries) - 9) << 16 | offset >> 8. Empty on the NV50
  // family, whose RAMHT word is in RAMFC 0x80.
  [[nodiscard]] Optional<uint32_t> nv04_config(uint32_t offset) const;

 private:
  [[nodiscard]] Optional<uint32_t> find(uint32_t channel, uint32_t handle) const;
  bool used(uint32_t slot) const { return (used_[slot >> 6] >> (slot & 63)) & 1; }
  uint32_t hash_channel(uint32_t channel) const { return nv50_ ? 0 : channel; }

  ByteView table_;
  NvMemFifoGeneration generation_ = NvMemFifoGeneration::Unknown;
  bool nv50_ = false;
  uint32_t bits_ = 0;
  uint32_t search_ = 0;
  uint32_t count_ = 0;
  uint32_t channels_ = 0;
  uint64_t used_[kNvmfRamhtMaxEntries / 64] = {};
};

}  // namespace hardware::nv_memfifo
