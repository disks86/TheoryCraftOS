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

// BAR1 and BAR2 set-up (docs/Hardware/Nvidia/MemoryAndFifo.md 5.3, 7.5, 7.6, 9.4 and 9.6): the NV50 family's shared BAR instance block
// with its two DMA objects and the remap clear, and the GF100+ per-BAR instance blocks with their bindings, the "NvBar2Halve" option and
// the bind waits. The page tables of the BAR address spaces are built by the address-space walker (NvMemFifoAddressSpace); BAR2 must
// have all of them allocated before it is bound, since page tables are themselves reached through it.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_memfifo {

// ---- NV50 family (7.5) ----

inline constexpr uint32_t kNvmfNv50BarBlockBytes = 0x20000;
inline constexpr uint64_t kNvmfNv50Bar2Start = uint64_t{1} << 32;   // BAR2 ("BAR3" in PCI) is mapped at 4 GiB of its address space

struct NvMemFifoNv50Bars {
  uint64_t instance_address = 0;   // VRAM address of the 0x20000-byte BAR instance block, 4 KiB aligned
  ByteView block;                  // the CPU's view of that block (at least 0x20000 bytes)
  uint64_t bar1_bytes = 0;         // PCI sizes of BAR1 and of the instance-memory BAR
  uint64_t bar2_bytes = 0;
  uint32_t bar1_dma_offset = 0;    // the two 24-byte DMA objects, 16-byte aligned, after the page directory
  uint32_t bar2_dma_offset = 0;
};

// The 24-byte BAR DMA object of 7.5 step 3 for [start, start + bytes).
[[nodiscard]] bool nvmf_nv50_bar_dma_object(ByteView object, uint64_t start, uint64_t bytes);

// 0x001900-0x00191c = 0, the BAR2 DMA object, 0x001704 = block >> 12 then | 0x40000000, 0x00170c, the BAR1 DMA object, 0x001708, the BAR
// flush. Unsupported outside NV50/G84; BadArgument (nothing written) for a block, size or offset that does not fit; Timeout if the flush
// does not finish.
[[nodiscard]] NvMemFifoWait nvmf_nv50_bar_setup(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                const NvMemFifoNv50Bars& bars);
// 0x00170c = 0, 0x001708 = 0.
[[nodiscard]] NvMemFifoWait nvmf_nv50_bar_disable(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0);

// ---- GF100 and later, non-GSP (7.6) ----

struct NvMemFifoGf100Bar {
  uint32_t bar = 1;                     // 1 or 2
  ByteView block;                       // the CPU's view of the BAR's 4 KiB instance block
  uint64_t block_address = 0;           // its address, 4 KiB aligned, below 2^40
  NvMemFifoAperture block_aperture = NvMemFifoAperture::Vram;
  NvMemFifoPdb space;                   // the BAR address space's root; `limit` is filled in from bar_bytes
  uint64_t bar_bytes = 0;               // the PCI BAR size; the address space starts at 0
  bool halve = false;                   // BAR2 only, "NvBar2Halve": map half, OR 0x40000000 into the binding
};

// The binding value: 0x80000000 | target << 28 | block >> 12 (| 0x40000000 when halved); empty when it does not fit.
[[nodiscard]] Optional<uint32_t> nvmf_gf100_bar_binding(const NvMemFifoGf100Bar& bar);
// Joins the block to the space (PDB, limit = size - 1), writes the binding (BAR1 0x001704 / TU102+ 0xb80f40, BAR2 0x001714 / 0xb80f48)
// and waits (GF100-GM10x two flushes, GM107+ the bind status). Unsupported before GF100, on Tegra (no BARs to bind) and on GSP-RM-only
// chips.
[[nodiscard]] NvMemFifoWait nvmf_gf100_bar_bind(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                const NvMemFifoGf100Bar& bar);
// Clears bit 31 of the binding and waits the same way.
[[nodiscard]] NvMemFifoWait nvmf_gf100_bar_unbind(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                  uint32_t bar);

}  // namespace hardware::nv_memfifo
