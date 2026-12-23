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

// The MMU of Maxwell and Pascal as this unit uses it (docs/Hardware/Nvidia/MaxwellPascal.md sections 5.2, 5.5, 9.1-9.4, 14.3): the
// chip's rules for an address space (page sizes, address bits, big page size), the instance-block page-directory word, the TLB invalidate
// of 9.4 with its host flush, the replay and cancel invalidates of the Pascal replayable faults, and the BAR1/BAR2 bindings with the BAR
// fault recovery. The page tables themselves are built by MemoryAndFifo's address-space walker (NvMemFifoAddressSpace), whose v1 and v2
// formats are the ones of 9.2; this part decides what the walker is given on each chip.
//
//   nv_memfifo::NvMemFifoSpaceConfig config;
//   nvmaxwell_space_config(chip, 0, bytes, nvmaxwell_big_page_bytes(mode), &config);
//   space.initialize(mf, config);  ... space.map(...) ...
//   nvmaxwell_tlb_invalidate(chip, bar0, time, root.aperture, root.address, NvMaxwellInvalidateScope::Space);
//   nvmaxwell_bind_instance(chip, block, space.pdb().value(), false);
//
// Not synchronized: the memory manager of the device serializes changes to one space and the invalidates.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellKinds.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_maxwell {

// ---- 9.1, 9.2: address spaces ----

// The virtual address bits of 9.1: 40 on Maxwell (v1), 49 on Pascal (v2).
inline uint8_t nvmaxwell_va_bits(const NvMaxwellChip& chip) { return chip.is_pascal() ? 49 : 40; }
// System memory DMA addresses on Pascal are 47 bits (9.1); Maxwell's v1 PTE holds 40.
inline uint8_t nvmaxwell_sysmem_bits(const NvMaxwellChip& chip) { return chip.is_pascal() ? 47 : 40; }

// The MemoryAndFifo configuration of a space [start, start + bytes) with big pages of `big_page_bytes`: GM107/GM108 the global size the
// MMU was set to (64 or 128 KiB, 0x100c80 bit 0), GM200..GM206 and GM20B 64 or 128 KiB per space, Pascal 64 KiB (plus 2 MiB pages in PD0).
// BadArgument for a size, alignment or big page size the chip cannot take.
[[nodiscard]] NvMaxwellStatus nvmaxwell_space_config(const NvMaxwellChip& chip, uint64_t start, uint64_t bytes, uint32_t big_page_bytes,
                                                     nv_memfifo::NvMemFifoSpaceConfig* out);

// ---- 9.3: kinds and compression ----

// The kind table of the chip (KindTables companion): GM107/GM108 the Fermi/Kepler set, GM200 and later the GM200 set.
ArrayView<const uint8_t> nvmaxwell_kind_table(const NvMaxwellChip& chip);
// Whether the host may back mappings with compression tags on this chip: GM107..GM206 and GM20B (9.3), GP10B (7.5, nvgpu); not the
// Pascal dGPUs, whose tag store base has no known rule (19), where compressed kinds always fall back.
inline bool nvmaxwell_compression_supported(const NvMaxwellChip& chip) { return !chip.is_pascal() || chip.tegra; }

struct NvMaxwellKindChoice {
  uint8_t kind = 0;          // what goes into the PTE
  bool compressed = false;   // tags must back the mapping
};
// 9.3: an invalid kind is refused (BadArgument); a compressed kind keeps compression only when the chip supports it, `tags` are allocated,
// the page is a big page (64 KiB and above: compression applies to big pages only, 9.2) and the memory is VRAM (system memory on the Tegra
// parts, which have no VRAM); otherwise it falls back to its uncompressed kind.
[[nodiscard]] NvMaxwellStatus nvmaxwell_choose_kind(const NvMaxwellChip& chip, uint8_t kind, nv_memfifo::NvMemFifoAperture aperture,
                                                    uint8_t page_shift, bool tags, NvMaxwellKindChoice* out);

// ---- 9.1: the instance block's page directory ----

// The root of a space as it goes into an instance block (+0x200 .. +0x20c): aperture bits 1:0, volatile bit 2 (set exactly for coherent
// system memory), Pascal's replay bits 4 and 5 (`replayable`: TEX and GCC faults go to the replayable fault buffer), VER2 bit 10 (Pascal),
// bit 11 for 64 KiB big pages (GM200+ per space; Pascal always), the address, limit = space end - 1. BadArgument for a root the chip
// cannot use: VRAM on Tegra, peer memory, a 64 KiB bit on GM107/GM108, 128 KiB pages on Pascal, replay before Pascal, a misaligned root.
[[nodiscard]] NvMaxwellStatus nvmaxwell_instance_pdb(const NvMaxwellChip& chip, const nv_memfifo::NvMemFifoPdb& root, bool replayable,
                                                     nv_memfifo::NvMemFifoPdb* out);
// The +0x200 word of that root (for checks and fault reports).
[[nodiscard]] NvMaxwellStatus nvmaxwell_pdb_word(const NvMaxwellChip& chip, const nv_memfifo::NvMemFifoPdb& root, bool replayable, uint32_t* out);
// Writes the root into the CPU's view of a 4 KiB instance block. BadArgument as above or for a block below 4 KiB.
[[nodiscard]] NvMaxwellStatus nvmaxwell_bind_instance(const NvMaxwellChip& chip, ByteView block, const nv_memfifo::NvMemFifoPdb& root,
                                                      bool replayable);

// ---- 9.4: TLB invalidate ----

enum class NvMaxwellInvalidateScope : uint8_t {
  Space,      // one address space: PAGE_ALL, the PDB written first
  BarSpace,   // a BAR address space: PAGE_ALL | HUB_ONLY, the PDB written first
  All,        // every address space: PAGE_ALL | ALL_PDB, no PDB
};
// 9.4: host flush (0x070000 = 1, bit 1 clear), a free invalidate slot (0x100c80 bits 23:16), the PDB (0x100cb8, Pascal also 0x100cec),
// 0x100cbc = 0x80000000 | type, then 0x100c80 bit 15 (each 2 s). Timeout, DeviceLost / PrivError (a dead read during a wait), BadArgument
// for a misplaced root.
[[nodiscard]] NvMaxwellStatus nvmaxwell_tlb_invalidate(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                       nv_memfifo::NvMemFifoAperture aperture, uint64_t pdb, NvMaxwellInvalidateScope scope);

// ---- 5.5, 5.7: replayable faults (Pascal) ----

enum class NvMaxwellReplay : uint8_t {
  Start,            // replay 1: the faulting units retry (after the page tables were fixed)
  CancelGlobal,     // replay 4: drop every faulting access
};
// The invalidate of every address space with the replay field set (Pascal only; Unsupported before).
[[nodiscard]] NvMaxwellStatus nvmaxwell_fault_replay(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                     NvMaxwellReplay replay);
// Replay 3 (cancel targeted) for one fault: the cancel client ID (bits 14:9), GPC ID (bits 19:15) and client type (bit 20) of the faulting
// unit. BadArgument for a client or GPC past its field.
[[nodiscard]] NvMaxwellStatus nvmaxwell_fault_cancel(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                     uint32_t client, uint32_t gpc, bool hub_client);

// ---- 5.2, 9.4: BAR1 / BAR2 ----

// 0x80000000 | instance >> 12 (bits 27:0), for an instance block 4 KiB aligned below 2^40.
[[nodiscard]] NvMaxwellStatus nvmaxwell_bar_block_word(uint64_t instance, uint32_t* out);
// BAR1 (0x001704, pending bits 1:0 of 0x001710) or BAR2 (0x001714, pending bits 3:2): the binding, then the pending bits polled to 0
// (2 s). GM20B and GP10B have BAR1 only (Unsupported for BAR2). The instance block must already hold the BAR space's root
// (nvmaxwell_bind_instance) and have been flushed to VRAM.
[[nodiscard]] NvMaxwellStatus nvmaxwell_bar_bind(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t bar,
                                                 uint64_t instance);
// The same register written 0 (9.4 step 3), and the same wait.
[[nodiscard]] NvMaxwellStatus nvmaxwell_bar_unbind(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t bar);
// The whole BAR set-up: the root into the block, the host flush, the binding and its wait.
[[nodiscard]] NvMaxwellStatus nvmaxwell_bar_setup(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t bar,
                                                  ByteView block, uint64_t instance, const nv_memfifo::NvMemFifoPdb& root);
// 14.3: after a BAR1/BAR2 MMU fault was fixed, 0x001718 is written with its own value. DeviceLost / PrivError for a dead read.
[[nodiscard]] NvMaxwellStatus nvmaxwell_bar_fault_recover(driver::IRegisterSpace& bar0);

}  // namespace hardware::nv_maxwell
