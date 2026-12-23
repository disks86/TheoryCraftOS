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

// Objects in instance memory and the RAMHT that names them (docs/Hardware/Nvidia/NV30NV40.md section 9: "RAMHT", "DMA objects", "Graphics
// and MPEG objects"). The hash, the context word and the probing are MemoryAndFifo's NvMemFifoRamht, run on the shadow of the RAMHT area;
// this class writes the changed entries to the hardware in the order that keeps every lookup consistent (a new entry's context word before
// its handle, a removed entry's handle before its context), and builds the 16-byte DMA objects, the 16-byte (Rankine) or 20-byte (Curie)
// PGRAPH objects and the 16-byte PMPEG object.
//
// RAMHT search depth: the register is programmed with search 128 bytes (16 entries from the hash slot) and bit 26 is never set, so an
// insertion that would land further away is refused (Full) instead of being placed where the hardware cannot find it (section 9).
//
// Not synchronized: the device serializes (its instance-memory lock).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRamht.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Instmem.hpp"

namespace hardware::nv_nv30 {

// The engine field of a RAMHT context word (section 9).
enum class Nv30Engine : uint8_t { Software = 0, Graphics = 1, Mpeg = 2 };

inline constexpr uint32_t kNv30MpegClass = 0x3174;
inline constexpr uint32_t kNv30RankineObjectBytes = 16;
inline constexpr uint32_t kNv30CurieObjectBytes = 20;

class Nv30Objects {
 public:
  Nv30Objects() = default;
  Nv30Objects(const Nv30Objects&) = delete;
  Nv30Objects& operator=(const Nv30Objects&) = delete;

  // Takes over the (zeroed) RAMHT area of `instmem`. Unsupported when instance memory is not ready.
  [[nodiscard]] Nv30Status initialize(const Nv30Chip& chip, Nv30Instmem& instmem);
  // The PFIFO RAMHT register value (0x002210).
  [[nodiscard]] Optional<uint32_t> ramht_config() const;
  const nv_memfifo::NvMemFifoRamht& ramht() const { return ramht_; }

  // ---- Objects (allocated in the object heap, written and committed) ----
  // A DMA object of class 0x02, 0x03 or 0x3d (section 9 word layout); `limit` is the size in bytes minus one. Returns its instance address.
  [[nodiscard]] Optional<uint32_t> create_dma(uint32_t cls, nv_memfifo::NvMemFifoDmaTarget target, nv_memfifo::NvMemFifoDmaAccess access,
                                              uint64_t start, uint64_t limit);
  // A DMA object over a window of the NV04 page-list GART at `gart_instance` (its first page's frame, PCI target).
  [[nodiscard]] Optional<uint32_t> create_gart_dma(uint32_t cls, uint32_t gart_instance, uint32_t gart_bytes, uint64_t start, uint64_t limit);
  // A PGRAPH object of class `cls`: word 0 = class, bit 19 (Rankine) or word 2 bit 24 (Curie) for a big-endian host.
  [[nodiscard]] Optional<uint32_t> create_graphics(uint32_t cls, bool big_endian);
  // The PMPEG object (class 0x3174).
  [[nodiscard]] Optional<uint32_t> create_mpeg();
  // Frees an object (zeroed first). False when `instance` is no object of this heap.
  [[nodiscard]] bool destroy(uint32_t instance, uint32_t bytes);

  // ---- RAMHT ----
  // Names `instance` (empty: a software object, the dummy instance 0x40) `handle` in `channel` for `engine`. BadArgument for a context
  // word that does not fit, Full when no slot within the search depth is free, Exists when the pair is taken.
  [[nodiscard]] nv_memfifo::NvMemFifoRamhtStatus bind(uint32_t channel, uint32_t handle, Nv30Engine engine, Optional<uint32_t> instance);
  [[nodiscard]] bool unbind(uint32_t channel, uint32_t handle);
  [[nodiscard]] Optional<uint32_t> lookup(uint32_t channel, uint32_t handle) const { return ramht_.lookup(channel, handle); }
  // Removes every entry of `channel` (a channel being freed). Returns how many were removed.
  uint32_t unbind_channel(uint32_t channel);

 private:
  [[nodiscard]] bool commit_window(uint32_t first_slot, bool context_first);
  [[nodiscard]] Optional<uint32_t> place(uint32_t bytes, ArrayView<const uint32_t> words);

  Nv30Instmem* instmem_ = nullptr;
  Nv30Chip chip_{};
  nv_memfifo::NvMemFifoRamht ramht_;
  ByteView table_;
};

}  // namespace hardware::nv_nv30
