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

// Instance-memory objects of the NVIDIA GPUs before and around the MMU (docs/Hardware/Nvidia/MemoryAndFifo.md 7.2, 7.3, 9.3, 9.4 and 9.7):
// the NV04-NV4x PRAMIN layout, the three pre-NV50 GARTs (NV04 page-list DMA object, NV41 and NV44 PCIe tables) with their init and flush
// register sequences, the DMA objects of every generation (NV04-NV4x, NV50/GF100, GF119 and GV100 display), and the NV50-family channel
// instance block with its engine-context pointer records and their unbind sequence.
//
// Object builders write words into a caller's view of instance memory (bounds-checked; nothing is written when a value does not fit).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_memfifo {

// ---- PRAMIN layout (7.2, 7.3) ----

struct NvMemFifoPraminLayout {
  uint32_t vbios_offset = 0, vbios_bytes = 0;
  uint32_t ramht_offset = 0, ramht_bytes = 0;
  uint32_t ramro_offset = 0, ramro_bytes = 0;
  uint32_t ramfc_offset = 0, ramfc_bytes = 0;
  uint32_t objects_offset = 0;
  uint32_t reserved_bytes = 0;   // NV04-NV3x: the 512 KiB laid out here; NV40: the area sized from the vertex units (7.3)
  uint32_t vertex_units = 0;     // NV40
};

// `pbus_units` is 0x001540 (NV40: [15:8] vertex-unit mask); ignored before NV40. False for a chip that has no PRAMIN layout (NV50+).
[[nodiscard]] bool nvmf_pramin_layout(const NvMemFifoChip& chip, uint32_t pbus_units, NvMemFifoPraminLayout* out);

// ---- Pre-NV50 GART (9.3) ----

inline constexpr uint32_t kNvmfNv04GartWord0 = 0x0002103d;      // PCI target, read-write, page table present, not linear
inline constexpr uint32_t kNvmfNv04GartMaxPages = 1u << 15;     // 128 MiB of 4 KiB pages
inline constexpr uint64_t kNvmfGartPage = 4096;
inline constexpr uint64_t kNvmfNv44DummyBytes = 16 * 1024;
inline constexpr uint64_t kNvmfNv44TableAlign = 512 * 1024;

// NV04-NV3x page-list DMA object: words 0 and 1 for `pages` pages. Its view must hold 8 + 4 x pages bytes.
[[nodiscard]] bool nvmf_nv04_gart_header(ByteView object, uint32_t pages);
// Page `index` of the list: physical | 3. Addresses are 32-bit and 4 KiB aligned.
[[nodiscard]] bool nvmf_nv04_gart_set(ByteView object, uint32_t index, uint64_t physical);
// NV41 PCIe table entry `index`: (physical >> 7) | 1, 39-bit addresses; clearing writes 0.
[[nodiscard]] bool nvmf_nv41_gart_set(ByteView table, uint32_t index, uint64_t physical);
[[nodiscard]] bool nvmf_nv41_gart_clear(ByteView table, uint32_t index);
// NV44 PCIe table: four 27-bit page numbers packed in 16 bytes. Set rewrites the page's group; clear points the slot at the dummy page.
[[nodiscard]] bool nvmf_nv44_gart_set(ByteView table, uint32_t index, uint64_t physical);
[[nodiscard]] bool nvmf_nv44_gart_page(ConstByteView table, uint32_t index, uint64_t* physical);
// Fills every slot of a new table with the dummy page.
[[nodiscard]] bool nvmf_nv44_gart_fill(ByteView table, uint64_t dummy);

// The init and flush sequences (9.3). Flushes poll for 2000 ms and return false on timeout (after writing the closing 0).
[[nodiscard]] bool nvmf_nv41_gart_init(driver::IRegisterSpace& bar0, uint64_t table_address);
[[nodiscard]] bool nvmf_nv41_gart_flush(driver::IRegisterSpace& bar0, driver::ITimeSource& time);
// `table_vram` is the table's VRAM address (512 KiB aligned), `pages` the GART size in pages (a multiple of 4).
[[nodiscard]] bool nvmf_nv44_gart_init(driver::IRegisterSpace& bar0, uint64_t table_vram, uint64_t dummy, uint32_t pages);
// `gart_bytes` is the GART aperture size; 0x100814 gets gart_bytes - 4096 (the last page).
[[nodiscard]] bool nvmf_nv44_gart_flush(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint64_t gart_bytes);

// ---- DMA objects (9.7) ----

enum class NvMemFifoDmaTarget : uint8_t { Vm, Vram, Pci, PciNonSnooped };
enum class NvMemFifoDmaAccess : uint8_t { Vm, ReadWrite, ReadOnly, WriteOnly };
inline constexpr uint32_t kNvmfDmaFromMemory = 0x002;
inline constexpr uint32_t kNvmfDmaToMemory = 0x003;
inline constexpr uint32_t kNvmfDmaInMemory = 0x03d;

// NV04-NV4x: 16 bytes. `start` and `limit` (= end - start, the length minus 1) are 32-bit DMA addresses. A VM target becomes a PCI
// read-write object (the NV41/NV44 GART address space). Use nvmf_nv04_gart_dma_object for the NV04 page-list GART.
[[nodiscard]] bool nvmf_nv04_dma_object(ByteView object, uint32_t cls, NvMemFifoDmaTarget target, NvMemFifoDmaAccess access, uint64_t start,
                                        uint64_t limit);
// NV04-NV3x VM target through the page-list GART: start 0 copies the list's own header, else the page frame comes from GART entry
// start >> 12. Read-write, PCI.
[[nodiscard]] bool nvmf_nv04_gart_dma_object(ByteView object, ConstByteView gart, uint32_t cls, uint64_t start, uint64_t limit);

// NV50 and GF100: 24 bytes.
struct NvMemFifoDmaObject {
  uint32_t cls = kNvmfDmaInMemory;
  NvMemFifoDmaTarget target = NvMemFifoDmaTarget::Vm;
  NvMemFifoDmaAccess access = NvMemFifoDmaAccess::Vm;
  uint64_t start = 0;
  uint64_t limit = 0;      // last byte (start + size - 1), 40-bit
  uint8_t priv = 0;        // 0 VM, 1 user, 2 supervisor only
  uint8_t kind = 0;        // 0 pitch; NV50 0x7f / GF100 0xff "VM"
  uint8_t comp = 0;        // NV50: 0 none, 1, 2, 3 VM
  uint8_t part = 0;        // NV50 word 5 [17:16] partition cycle (0 VM, 1 256 B, 2 1 KiB); GF100 the unnamed word 5 field (nouveau: 2 / 0)
  uint8_t encryption = 0;  // NV50 word 5 [19:18], G84+ (0 no, 1 yes, 2 VM)
  uint16_t comptag_base = 0, comptag_limit = 0;   // NV50 word 4
  uint16_t comp_base = 0;  // NV50 word 5 [15:0], compression base address bits 31:16
};
// nouveau's defaults for a target (physical: priv 1, part 1 (NV50) / 2 (GF100), comp 0, kind 0; VM: every field VM).
NvMemFifoDmaObject nvmf_dma_object_defaults(const NvMemFifoChip& chip, NvMemFifoDmaTarget target, uint64_t start, uint64_t limit);
[[nodiscard]] bool nvmf_nv50_dma_object(const NvMemFifoChip& chip, const NvMemFifoDmaObject& o, ByteView object);

// Display DMA objects: GF119-GP10x (24 bytes) and GV100+ (20 bytes, the published v03 encoding: 1 VRAM, 3 coherent, 2 non-coherent).
// GF119-GP10x refuse system-memory targets (no source gives their encoding; status file). `small_pages` defaults to true for physical
// targets; `kind` is the block-linear request (GF119: the kind value, 0xff VM; GV100: any non-zero sets bit 20).
[[nodiscard]] bool nvmf_display_dma_object(const NvMemFifoChip& chip, NvMemFifoDmaTarget target, NvMemFifoDmaAccess access, uint64_t start,
                                           uint64_t limit, uint8_t kind, bool small_pages, ByteView object);

// ---- NV50-family channel instance block (9.4) ----

struct NvMemFifoNv50Channel {
  uint32_t ramfc = 0, ramfc_bytes = 0;
  uint32_t engines = 0, engines_bytes = 0;
  uint32_t cache = 0, cache_bytes = 0;
  uint32_t page_directory = 0, page_directory_bytes = 0;
  uint32_t ramht = 0, ramht_bytes = 0;
};
[[nodiscard]] bool nvmf_nv50_channel_layout(const NvMemFifoChip& chip, NvMemFifoNv50Channel* out);
// Offset in the instance block of the engine-context record of PFIFO engine `engine` (3.5 numbering: 1 GR, 2 MPEG, 3 CE, 4 VP, 5 CIPHER,
// 6 BSP; NV50: 1 GR, 2 MPEG). Empty for an engine without a slot.
[[nodiscard]] Optional<uint32_t> nvmf_nv50_engine_slot(const NvMemFifoChip& chip, uint32_t engine);
// The 24-byte engine-context pointer (envytools word 3 form: (limit >> 32) << 24 | start >> 32).
[[nodiscard]] bool nvmf_nv50_engine_bind(ByteView record, uint64_t start, uint64_t size);
// Unbind: unload the context (0x00b860 or 0x002520, 0x0032fc poll for 2000 ms), restore, zero the record. Returns false on a timeout,
// with the register restored and the record zeroed all the same (nouveau's order).
[[nodiscard]] bool nvmf_nv50_engine_unbind(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t engine,
                                           uint64_t instance_address, ByteView record);

}  // namespace hardware::nv_memfifo
