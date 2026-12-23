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

// Buffer placement of an R300-R500 Radeon (docs/Hardware/AMD/R300.md 7.1 step 9, 9.6): video memory and GART ("GTT") buffers at
// 32-bit GPU addresses, the GART table (in video memory for the PCIE GART and the RS600 page tables, which must never move while
// enabled; in DMA memory for the PCI and chipset GARTs), and the dummy page every unused GART entry points at. GTT buffers are DMA
// memory bound through RadeonKmsCore's AmdRadeonGart (the shadow table, bind and unbind, resume rewrite), so the GPU sees them at
// gtt_start + their GTT offset.
//
// Address ranges come from two RangeAllocators (video memory offsets from the frame-buffer start, GTT offsets), one lock over both.
// A video-memory buffer has a CPU view when it lies inside the CPU-visible aperture the device mapped; one beyond it has none (the CPU
// reaches it only through a GTT copy, 9.6).
//
// AGP (GartKind::Agp) has no GART of the chip's own: the bridge's aperture translates, and this OS drives no AGP bridge GART. GTT
// buffers are refused there (BufferStatus::NoGart); AGP is off unless asked for (4), so a default start never sees it.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Family.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Gart.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonMemory.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::amd_r300 {

enum class Domain : uint8_t { Vram, Gtt };
enum class BufferStatus : uint8_t { Ok, OutOfMemory, NoSpace, BadRequest, NoGart, NotReady };
const char* buffer_status_name(BufferStatus status);

// One buffer. Move-only; give it back with AmdR300Buffers::destroy() (the destructor of a live buffer releases only its DMA memory and
// cannot unbind it, so destroy() is the way).
struct GpuBuffer {
  Domain domain = Domain::Vram;
  uint64_t offset = 0;        // in its domain (from the frame-buffer start, or from gtt_start)
  uint64_t gpu_address = 0;
  uint64_t bytes = 0;         // rounded up to 4 KiB
  ByteView cpu;               // empty for a video-memory buffer beyond the visible aperture
  driver::DmaBuffer system;   // GTT buffers: the pages
  bool live() const { return bytes != 0; }
  uint64_t bus_address() const { return system.bus(); }
};

class AmdR300Buffers {
 public:
  static constexpr uint32_t kRanges = 512;
  static constexpr uint32_t kBindChunk = 64;   // pages handed to AmdRadeonGart::bind at a time (on the stack)
  static constexpr uint32_t kGartFlags = amd_radeon::gart_flag::kValid | amd_radeon::gart_flag::kReadable |
                                         amd_radeon::gart_flag::kWritable | amd_radeon::gart_flag::kSnooped;

  AmdR300Buffers(allocators::IAllocator& allocator, const AmdR300Chip& chip) : allocator_(allocator), chip_(chip) {}
  AmdR300Buffers(const AmdR300Buffers&) = delete;
  AmdR300Buffers& operator=(const AmdR300Buffers&) = delete;

  // Video memory: `layout` from compute_layout(), `aperture` the CPU view of the visible part (may be empty: no CPU views).
  [[nodiscard]] BufferStatus init_vram(const AddressLayout& layout, ByteView aperture);
  // The dummy page (4 KiB DMA memory, below 4 GiB: the PCI GART entry is 32 bits) and the GART table memory for the chip's GART form:
  // `table` receives its CPU view, `table_address` its bus address (PCI, chipset) or GPU address (PCIE, RS600, at the start of video
  // memory, which must then be CPU-visible). Call after init_vram().
  [[nodiscard]] BufferStatus init_gart_memory(ByteView* table, uint64_t* table_address);
  uint64_t dummy_page_bus() const { return dummy_.bus(); }
  // The GTT range, once the GART object exists: AmdRadeonGart::init must already have run with dummy_page_bus(). Writes every
  // table entry from the shadow (all at the dummy page) and flushes.
  [[nodiscard]] BufferStatus init_gtt(amd_radeon::AmdRadeonGart& gart);
  // Everything forgotten (the device stops); buffers must have been destroyed. Frees the dummy page and a DMA GART table.
  void shutdown();

  // A buffer of at least `bytes` in `domain`, aligned to `alignment` (a power of two; at least 4 KiB is used).
  [[nodiscard]] BufferStatus create(Domain domain, uint64_t bytes, uint64_t alignment, GpuBuffer* out);
  void destroy(GpuBuffer& buffer);

  uint64_t vram_free_bytes() const;
  const AddressLayout& layout() const { return layout_; }

 private:
  [[nodiscard]] BufferStatus create_gtt(uint64_t bytes, uint64_t alignment, GpuBuffer* out);
  [[nodiscard]] bool bind_pages(uint64_t gtt_offset, uint64_t bus, uint64_t pages);
  driver::DmaZone system_zone() const { return chip_.dma_address_bits() > 32 ? driver::DmaZone::Anywhere : driver::DmaZone::Below4G; }

  allocators::IAllocator& allocator_;
  AmdR300Chip chip_;   // a copy: callers may pass a temporary
  AddressLayout layout_;
  ByteView aperture_;
  driver::DmaBuffer dummy_;
  driver::DmaBuffer table_dma_;
  uint64_t table_vram_offset_ = 0, table_vram_bytes_ = 0;
  amd_radeon::AmdRadeonGart* gart_ = nullptr;
  mutable kernel::Mutex lock_;   // the two range allocators
  RangeAllocator<kRanges> vram_;
  RangeAllocator<kRanges> gtt_;
  bool vram_ready_ = false, gtt_ready_ = false;
};

}  // namespace hardware::amd_r300
