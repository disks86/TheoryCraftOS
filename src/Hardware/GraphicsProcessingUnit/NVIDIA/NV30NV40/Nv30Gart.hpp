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

// The GART (docs/Hardware/Nvidia/NV30NV40.md section 9 "GART formats", section 7 step 10): system memory the GPU reads through one of three
// page tables in instance memory, built with MemoryAndFifo's encoders.
//
//   NV04 PCI table  every Rankine chip, NV40, NV45, NV44A, and any board on AGP or PCI: a 128 MiB aperture whose page list is itself a DMA
//                   object (class 0x3d). A DMA object over part of it takes the first page's frame, so such a window must be physically
//                   contiguous; create_dma_object checks that and refuses a window that is not.
//   NV41 table      NV41-NV43, NV47, NV49, NV4B on PCI Express: 512 MiB, one word per page, flushed through 0x100810.
//   NV44 table      NV44, NV46, NV4C, NV4E, 0x6x on PCI Express: 512 MiB, four 27-bit frames per 16 bytes, a 512 KiB-aligned table, unmapped
//                   pages pointing at a dummy page; flushed through 0x100808.
//
// The AGP aperture itself is not used: programming it needs the host bridge's AGP GART, which this OS does not drive, and the document lets
// an AGP board use the NV04 table instead (status file). GART offset 0 is never handed out (the NV04 table's own object covers it).
//
// Not synchronized: the device serializes (its instance-memory lock). map/unmap flush with a 2 s poll through the time source, so they
// may sleep.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Instmem.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Objects.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::nv_nv30 {

inline constexpr uint64_t kNv30Nv04GartBytes = 128ull << 20;
inline constexpr uint64_t kNv30PcieGartBytes = 512ull << 20;

class Nv30Gart {
 public:
  explicit Nv30Gart(allocators::IAllocator& allocator) : allocator_(allocator) {}
  Nv30Gart(const Nv30Gart&) = delete;
  Nv30Gart& operator=(const Nv30Gart&) = delete;

  // Builds the table for the chip (`pcie`: the board is on PCI Express, so the chip table's format applies) and turns it on. OutOfMemory
  // when the table or the NV44 dummy page cannot be allocated; Timeout when the first flush does not finish. On failure nothing stays
  // allocated.
  [[nodiscard]] Nv30Status initialize(const Nv30Chip& chip, Nv30Instmem& instmem, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                      bool pcie);
  // Leaves the table: frees it (NV04) and the dummy page. The registers keep pointing at it; call before the device is reset.
  void shutdown();

  bool ready() const { return ready_; }
  Nv30GartKind kind() const { return kind_; }
  uint64_t aperture_bytes() const { return aperture_; }
  uint32_t table_instance() const { return table_; }
  uint64_t dummy_bus() const { return dummy_.bus(); }

  // Maps `pages` (bus addresses, 4 KiB aligned, below 4 GiB on the NV04 table) at a free range of the aperture and flushes. Empty when the
  // aperture has no room (an ordinary outcome), a page is bad, or the flush timed out (the range is unmapped again).
  [[nodiscard]] Optional<uint64_t> map(ArrayView<const uint64_t> pages);
  // Unmaps the range map() returned and flushes.
  [[nodiscard]] Nv30Status unmap(uint64_t offset);
  // The bus address GART offset `offset` points at; empty when unmapped.
  [[nodiscard]] Optional<uint64_t> translate(uint64_t offset) const;

  // A DMA object over [offset, offset + bytes) of the aperture (section 9): NV04 table: the first page's frame with the PCI target,
  // refused unless the window is physically contiguous; NV41/NV44: the PCI target with the aperture offset as its start.
  [[nodiscard]] Optional<uint32_t> create_dma_object(Nv30Objects& objects, uint32_t cls, nv_memfifo::NvMemFifoDmaAccess access, uint64_t offset,
                                                     uint64_t bytes);

 private:
  [[nodiscard]] bool set_page(uint32_t index, uint64_t physical);
  [[nodiscard]] bool clear_page(uint32_t index);
  [[nodiscard]] bool commit_pages(uint32_t first, uint32_t count);
  [[nodiscard]] bool flush();
  [[nodiscard]] Optional<uint32_t> entry_offset(uint32_t index) const;

  allocators::IAllocator& allocator_;
  Nv30Instmem* instmem_ = nullptr;
  driver::IRegisterSpace* bar0_ = nullptr;
  driver::ITimeSource* time_ = nullptr;
  Nv30GartKind kind_ = Nv30GartKind::Nv04;
  uint64_t aperture_ = 0;
  uint32_t table_ = 0;
  uint32_t table_bytes_ = 0;
  bool table_from_heap_ = false;
  bool ready_ = false;
  driver::DmaBuffer dummy_;
  RangeAllocator<512> space_;
};

}  // namespace hardware::nv_nv30
