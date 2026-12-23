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

// Instance memory of an NV30/NV40-family chip (docs/Hardware/Nvidia/NV30NV40.md sections 6 "PRAMIN and instance memory" and 9 "Address
// spaces", "Fixed instance-memory layout"; section 7 step 9): the end of VRAM, laid out by the MemoryAndFifo unit (nvmf_pramin_layout:
// RAMHT, RAMFC, RAMRO and the object heap), reached through the 1 MiB PRAMIN window of BAR0 (0x700000), above that window through the
// instance aperture (BAR2 on native PCI Express Curie chips, BAR3 on native AGP/PCI ones; offset = instance address) or, when no aperture
// is mapped, through PEEPHOLE at the VRAM address the reversal units give.
//
// The part of instance memory inside the PRAMIN window has a CPU-side copy (the shadow). The structures the driver builds (RAMHT, RAMFC
// entries, DMA and graphics objects, the GART tables) are written into the shadow with the MemoryAndFifo builders, which take a ByteView,
// and then committed word by word to the hardware; a commit ends with a read-back, because PRAMIN writes are posted (section 6). What the
// GPU writes by itself (a RAMFC entry saved on a channel switch, context images) is not in the shadow until refresh() reads it back.
//
// The heap: Rankine has one (the 512 KiB area after RAMRO: objects, contexts and the NV04 GART table). Curie has three regions of the area
// that section 9 sizes as "32 contexts + 512 KiB GART + 512 KiB objects": objects from 0x40000 to 0x80000 (inside the window, so every
// RAMHT-reachable object is shadowed), the GART table's 512 KiB block at 0x80000 (512 KiB aligned, as the NV44 table needs) and the context
// images from 0x100000 to the end. That split is this unit's decision (status file).
//
// Not synchronized: the device serializes every call (its instance-memory lock). Nothing here may run in an interrupt routine.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Status.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::nv_nv30 {

inline constexpr uint32_t kNv30PraminBase = 0x700000;
inline constexpr uint32_t kNv30PraminBytes = 0x100000;
inline constexpr uint32_t kNv30CurieObjectsEnd = 0x80000;     // Curie object heap: layout.objects_offset .. 0x80000
inline constexpr uint32_t kNv30CurieGartBlock = 0x80000;      // Curie GART table block (512 KiB)
inline constexpr uint32_t kNv30CurieGartBytes = 0x80000;
inline constexpr uint32_t kNv30CurieContextsStart = 0x100000; // Curie context images: 0x100000 .. end

// Which heap an allocation comes from. Rankine has one heap for all three.
enum class Nv30InstRegion : uint8_t { Objects, Contexts };

// The VRAM address of instance address `instance` (section 6): instance memory is laid out backwards from the end of VRAM in reversal
// units of `unit` bytes and ascending inside each unit: vram - ((a / u) + 1) * u + a % u. Empty when the address does not lie in VRAM.
[[nodiscard]] Optional<uint64_t> nv30_instance_vram_address(uint64_t vram_bytes, uint32_t unit, uint32_t instance);

struct Nv30InstmemConfig {
  uint64_t vram_bytes = 0;                       // 0x10020c & 0xff000000 (Nv30Memory)
  uint32_t pbus_units = 0;                       // PBUS 0x001540 (Curie: the vertex units size the area)
  driver::IRegisterSpace* aperture = nullptr;    // BAR2 / BAR3, offset = instance address; null: PEEPHOLE above the PRAMIN window
};

class Nv30Instmem {
 public:
  explicit Nv30Instmem(allocators::IAllocator& allocator) : shadow_(allocator) {}
  Nv30Instmem(const Nv30Instmem&) = delete;
  Nv30Instmem& operator=(const Nv30Instmem&) = delete;

  // Lays the area out, allocates the shadow, zeroes RAMHT, RAMFC and RAMRO in the hardware (section 7 step 9) and sets the heaps up.
  // BadArgument when VRAM is smaller than the instance area or the aperture is shorter than it; OutOfMemory when the shadow cannot be
  // allocated; Unsupported for a chip MemoryAndFifo does not lay out.
  [[nodiscard]] Nv30Status initialize(const Nv30Chip& chip, driver::IRegisterSpace& bar0, const Nv30InstmemConfig& config);

  bool ready() const { return ready_; }
  const nv_memfifo::NvMemFifoChip& fifo_chip() const { return fifo_chip_; }
  const nv_memfifo::NvMemFifoPraminLayout& layout() const { return layout_; }
  uint32_t bytes() const { return bytes_; }                  // the instance area (nv30_instance_bytes)
  uint32_t shadow_bytes() const { return static_cast<uint32_t>(shadow_.size()); }
  uint64_t vram_bytes() const { return vram_bytes_; }
  // The VRAM address of an instance address of this chip (reversal unit of Nv30Chip).
  [[nodiscard]] Optional<uint64_t> vram_address(uint32_t instance) const;

  // ---- Heap ----
  // `alignment` a power of two, at least 16. Empty when the region is full (an ordinary outcome) or the request is bad.
  [[nodiscard]] Optional<uint32_t> allocate(Nv30InstRegion region, uint32_t bytes, uint32_t alignment);
  // Gives back an allocation (its first byte). False when `instance` is not an allocation.
  [[nodiscard]] bool release(uint32_t instance);
  // Curie: the GART table block (fixed, not in the heap). Empty on Rankine, whose NV04 table comes from the heap.
  [[nodiscard]] Optional<uint32_t> curie_gart_block() const;

  // ---- Access ----
  // The shadow of [offset, offset + bytes). An empty view when the range is not wholly inside the shadow.
  ByteView shadow(uint32_t offset, uint32_t bytes);
  // Writes the shadow's words of the range to the hardware, then reads the last one back. False for a range outside the shadow or not
  // 4-byte aligned.
  [[nodiscard]] bool commit(uint32_t offset, uint32_t bytes);
  // Reads the hardware's words of the range into the shadow.
  [[nodiscard]] bool refresh(uint32_t offset, uint32_t bytes);
  // One word, everywhere in the instance area (into the shadow too when it is inside it). Not read back: call flush().
  [[nodiscard]] bool write32(uint32_t offset, uint32_t value);
  // One word from the hardware.
  [[nodiscard]] bool read32(uint32_t offset, uint32_t* value);
  // Fills a 4-byte aligned range with `value`, then reads the last word back.
  [[nodiscard]] bool fill(uint32_t offset, uint32_t bytes, uint32_t value);
  // Writes `words` from `offset` (not shadowed beyond the window), then reads the last one back.
  [[nodiscard]] bool write_words(uint32_t offset, ArrayView<const uint32_t> words);

 private:
  [[nodiscard]] bool in_area(uint32_t offset, uint32_t bytes) const;
  [[nodiscard]] bool hw_write(uint32_t offset, uint32_t value);
  [[nodiscard]] bool hw_read(uint32_t offset, uint32_t* value);

  ByteBuffer shadow_;
  driver::IRegisterSpace* bar0_ = nullptr;
  driver::IRegisterSpace* aperture_ = nullptr;
  Nv30Chip chip_{};
  nv_memfifo::NvMemFifoChip fifo_chip_{};
  nv_memfifo::NvMemFifoPraminLayout layout_{};
  uint64_t vram_bytes_ = 0;
  uint32_t bytes_ = 0;
  bool ready_ = false;
  RangeAllocator<256> objects_;
  RangeAllocator<64> contexts_;
};

}  // namespace hardware::nv_nv30
