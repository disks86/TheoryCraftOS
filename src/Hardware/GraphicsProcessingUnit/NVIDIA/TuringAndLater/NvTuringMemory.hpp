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

// Memory management of the Turing-and-later family through MemoryAndFifo (docs/Hardware/Nvidia/TuringAndLater.md 9.1 to 9.6, and the
// quirks of 16 that belong here). MemoryAndFifo owns the page-table walker, the entry encoders, the instance-block PDB, the TLB
// invalidate and the BAR binding of every NVIDIA generation; this file adds this family's choices on top of them:
//
//   - 9.1: the format per chip (version 2 with 49 VA bits on Turing to Ada, version 3 with 57 on Hopper and Blackwell), 64 KiB big
//     pages (the only size nouveau programs here), and an address space created with them;
//   - 9.4 and 16: the kind a mapping carries (SMSKED_MESSAGE refused, compressible kinds only under GSP-RM, the GA102 post-L2
//     compression page rule, `_DISABLE_PLC` when PLC is off for the GPU) and, on Turing, COMPTAGLINE = 1 + (pa >> 16) per page;
//   - 9.5: TLB invalidation with the acknowledgement rule (global when memory is unmapped or its rights reduced), and the BAR TLB flush
//     of 16 (ALL_PDB | HUB_ONLY, 0x7);
//   - 9.6: BAR1 and BAR2 binding with DEBUG_CYA = 0 (nouveau's default; RM writes 1: either works, 19), followed by the BAR TLB flush.
//
// Register access is BAR0 through IRegisterSpace and the waits go through the ITimeSource given. The address space itself is the caller's
// (NvMemFifoAddressSpace, which allocates its tables from the INvMemFifoTableMemory it was made with); nothing here allocates.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBar.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChip.hpp"

namespace hardware::nv_turing {

enum class NvTuringMemStatus : uint8_t {
  Ok,
  Unsupported,    // the step belongs to GSP-RM on this chip, or the chip has no such thing
  BadArgument,    // an address, size, kind or BAR number outside its range
  Timeout,        // a TLB invalidate or a BAR bind did not finish within 2 s (6)
  Dead,           // BAR0 answered all-ones
  OutOfMemory,    // a page table could not be allocated (what the call mapped was taken out again)
  AlreadyMapped,  // part of the range is mapped: nothing changed
  Failed,         // another MemoryAndFifo refusal
};
[[nodiscard]] const char* nv_turing_mem_status_name(NvTuringMemStatus status);

// ---- 9.1: the format ----

struct NvTuringMmuFormat {
  uint8_t version = 2;                 // page-table format version: 2 (Turing to Ada) or 3 (Hopper, Blackwell)
  uint8_t va_bits = 49;                // 49 or 57
  uint8_t levels = 5;                  // directory levels + the page table: PDE3..PDE0 + PT (v2), PDE4..PDE0 + PT (v3)
  uint32_t big_page_bytes = 0x10000;   // 64 KiB
  bool comptagline = false;            // Turing: compressed PTEs carry COMPTAGLINE (9.4)
};
[[nodiscard]] NvTuringMmuFormat nv_turing_mmu_format(const NvTuringChip& chip);

// Initialises `space` for `chip` over [start, start + bytes) with 64 KiB big pages. BadArgument when the range is not 4 KiB aligned,
// empty or past the chip's VA bits; Failed when MemoryAndFifo refuses (no memory for the root).
[[nodiscard]] NvTuringMemStatus nv_turing_space_init(const NvTuringChip& chip, nv_memfifo::NvMemFifoAddressSpace& space, uint64_t start, uint64_t bytes);

// ---- 9.4, 16: mappings ----

struct NvTuringMemoryConfig {
  bool gsp_rm = false;               // compression tags exist only under GSP-RM (16): without it every compressible kind falls back
  bool disable_plc_globally = false; // RM's bDisablePostL2Compression (FB capability DISABLE_PLC_GLOBALLY)
  uint32_t l2_slices = 0;            // LTCs x slices per LTC, for the GA102 PLC page rule (0: unknown, no exclusion)
};

struct NvTuringMapping {
  uint64_t va = 0;
  uint64_t bytes = 0;
  nv_memfifo::NvMemFifoAperture aperture = nv_memfifo::NvMemFifoAperture::Vram;
  uint64_t physical = 0;             // physically contiguous: the first page (VRAM offset or bus address)
  uint8_t page_shift = 12;           // 12, 16 or 21
  uint8_t kind = 0x06;               // the kind asked for (9.4 table; NvTuringImage's nv_turing_image_kind)
  bool read_only = false, privileged = false, volatile_ = false;
};

// What nv_turing_map decided.
struct NvTuringMapResult {
  uint8_t kind = 0;                  // the kind of the first page
  bool compressed = false;           // compressible kind kept (GSP-RM, VRAM, 64 KiB or larger pages)
  uint32_t plc_disabled_pages = 0;   // pages mapped with the _DISABLE_PLC kind by the GA102 rule or the global switch
  uint32_t first_comptagline = 0;    // Turing compressed mappings: 1 + (physical >> 16); 0 otherwise
};

// The kind for one page: nv_turing_mapping_kind (refusal and fallback), compression only for VRAM pages of 64 KiB and more, then the
// PLC switch and the GA102 page rule. Empty when the kind may not be mapped at all (SMSKED_MESSAGE, above 0xf, INVALID).
[[nodiscard]] Optional<uint8_t> nv_turing_page_kind(const NvTuringChip& chip, const NvTuringMemoryConfig& config, uint8_t kind,
                                                    nv_memfifo::NvMemFifoAperture aperture, uint64_t physical, uint8_t page_shift);

// Maps `mapping` into `space` (initialised for `chip`), splitting it where the GA102 rule changes the kind from page to page, with the
// Turing COMPTAGLINE of each run. Nothing stays mapped when a part fails. The TLB invalidate after it is the caller's
// (nv_turing_tlb_invalidate with Map), since the space does not know which engines use it.
[[nodiscard]] NvTuringMemStatus nv_turing_map(const NvTuringChip& chip, const NvTuringMemoryConfig& config, nv_memfifo::NvMemFifoAddressSpace& space,
                                              const NvTuringMapping& mapping, NvTuringMapResult* result = nullptr);

// ---- 9.5: TLB invalidation ----

enum class NvTuringTlbReason : uint8_t {
  Map,       // new entries only: no acknowledgement
  Unmap,     // memory unmapped: global acknowledgement (9.5 step 2)
  Protect,   // permissions reduced: global acknowledgement
};

// 9.5 for the address space whose root is `pdb`: 0xb830a0/0xb830a4, 0xb830b0 = 0x80000000 | ALL_VA (| ACK_GLOBAL), poll bit 31 for 2 s.
// Used on both paths (the host owns the tables either way). Unsupported on Hopper and Blackwell, which 9.5 gives no register form for
// (MemoryAndFifo refuses VER3 chips; MEM_OP from a channel instead).
[[nodiscard]] NvTuringMemStatus nv_turing_tlb_invalidate(const NvTuringChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                         nv_memfifo::NvMemFifoAperture aperture, uint64_t pdb, NvTuringTlbReason reason);
// 16: the TLB flush for the BAR1 and BAR2 address spaces, ALL_PDB | HUB_ONLY (0x7 with ALL_VA).
[[nodiscard]] NvTuringMemStatus nv_turing_bar_tlb_flush(const NvTuringChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time);

// ---- VRAM written through a shadow ----

// For memory the CPU fills in a system-memory copy (a shadow) and that reaches VRAM only when it is written out, through the PRAMIN window
// (NvTuringInstmem): the instance blocks of the BARs and channels are built in their shadow, then written out before the GPU is told
// where they are. A caller whose views are the memory itself (a test, a BAR mapping) passes no sync.
class INvTuringVramSync {
 public:
  // The CPU wrote `bytes` (the shadow of the VRAM at `vram_address`, 4-byte aligned, a multiple of 4 bytes): write it to VRAM and make sure
  // the writes have arrived before returning. False when it could not be written (the GPU is gone, the address is outside VRAM).
  [[nodiscard]] virtual bool vram_written(uint64_t vram_address, ConstByteView bytes) = 0;

 protected:
  constexpr INvTuringVramSync() = default;
  ~INvTuringVramSync() = default;
};

// ---- 9.6: BAR1 and BAR2 ----

struct NvTuringBar {
  uint32_t bar = 2;                                     // 1 or 2
  ByteView block;                                       // the CPU's view of the BAR's 4 KiB instance block
  uint64_t block_address = 0;                           // its VRAM address, 4 KiB aligned
  const nv_memfifo::NvMemFifoAddressSpace* space = nullptr;   // the BAR's address space (initialised, starting at 0)
  uint64_t bar_bytes = 0;                               // the PCI size of the BAR (4.1)
  INvTuringVramSync* sync = nullptr;                    // when `block` is a shadow: written out before the bind register
};

// 9.6 steps 1 to 3: the PDB into the instance block (VER2, 64 KiB big pages, limit = BAR size - 1, the unused subcontexts INVALID),
// 0xb80f48 (BAR2) or 0xb80f40 (BAR1) = 0x80000000 | block >> 12 with DEBUG_CYA (bit 30) 0, the bind status poll, then the BAR TLB flush.
// Unsupported on GSP-only chips (GSP-RM binds the BARs); BadArgument for a BAR number, block, space or size that does not fit; Dead when
// `sync` could not write the block out (nothing was bound).
[[nodiscard]] NvTuringMemStatus nv_turing_bar_bind(const NvTuringChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvTuringBar& bar);
// 9.6 step 4: clear bit 31 and wait for the bind status.
[[nodiscard]] NvTuringMemStatus nv_turing_bar_unbind(const NvTuringChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t bar);

}  // namespace hardware::nv_turing
