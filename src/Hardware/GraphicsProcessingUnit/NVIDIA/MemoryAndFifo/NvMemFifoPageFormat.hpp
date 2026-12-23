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

// The GPU page-table formats of every NVIDIA generation with an MMU (docs/Hardware/Nvidia/MemoryAndFifo.md 9.5): the NV50 family, GF100
// (GF100-GM20x, dual page directory), GP100 "VER2" (GP100-AD10x, five levels) and GH100 "VER3" (six levels, PCF), as encoders and
// decoders of PDEs, dual PDEs and PTEs; the level geometry of each format (index bits, entry and table sizes); and kind validation with
// the compressed-to-uncompressed fallback of 9.5.5.
//
// An encoder checks every field against its width and the address against the aperture's range and the page alignment, and writes
// nothing (returns false) for a value the format cannot hold, so a mapping can never alias another address silently. Decoders accept any
// 64-bit pattern.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_memfifo {

// Where an entry points. A PDE has no peer target; a PDE's "invalid" aperture is `present = false`.
enum class NvMemFifoAperture : uint8_t { Vram, Peer, SystemCoherent, SystemNonCoherent };

// One page-table entry, in the union of the fields of all four formats. A field a format does not have must be left at its default, or
// the encoder refuses the entry.
struct NvMemFifoPte {
  bool valid = false;
  NvMemFifoAperture aperture = NvMemFifoAperture::Vram;
  uint64_t address = 0;          // physical address of the page (MCP7x stolen memory: the system address, see nvmf_nv50_vram_target)
  uint8_t kind = 0;
  uint8_t peer = 0;              // GF100 VRAM [31:29], VER2 [35:33], VER3 [63:61]
  bool read_only = false;
  bool privileged = false;
  bool volatile_ = false;        // GF100 bit 32, VER2 bit 3, VER3 PCF bit 0 (uncached)
  bool encrypted = false;        // GF100 bit 3, VER2 bit 4 (nouveau writes 0)
  bool atomic_disable = false;   // VER2 bit 7, VER3 PCF bit 3
  bool access_counting = false;  // VER3: an "ACE" PCF (bit 4 clear); nouveau never uses it
  bool lock = false;             // GF100 bit 35
  bool read_disable = false;     // GF100 bit 62
  bool write_disable = false;    // GF100 bit 63
  uint32_t comptag = 0;          // NV50 first tag [63:49]; GF100 COMPTAGLINE [60:44]; VER2 COMPTAGLINE [53:36] (VRAM only)
  uint8_t comp_mode = 0;         // NV50 [48:47]
  uint8_t contiguous_log2 = 0;   // NV50 [9:7]
  // Invalid-entry markers (valid = false):
  bool sparse = false;           // GF100 (GM200+) bit 32, VER2 bit 3, VER3 PCF 1
  bool use_small_table = false;  // the LPT "use the small-page table" marker: GF100 (GK104+) 0x2, VER2 bit 5, VER3 PCF 3
  bool mapped_nowhere = false;   // VER3 PCF 2
};

// One page-directory entry pointing at one table (NV50 PDE, VER2 PD3-PD1, VER3 PD4-PD1), or one half of a dual PDE.
struct NvMemFifoPdeTable {
  bool present = false;
  NvMemFifoAperture aperture = NvMemFifoAperture::Vram;   // never Peer
  uint64_t address = 0;
  bool volatile_ = false;       // GF100 VOL_SMALL/VOL_BIG, VER2 VOL; VER3: PCF bit 0 (uncached)
  bool ats_allowed = true;      // VER3: PCF bit 1 clear
  uint8_t peer = 0;             // GF100 big table in VRAM [31:28]; VER2 VRAM [35:33]
};

// NV50 PDE extras (9.5.1).
enum class NvMemFifoNv50PageSize : uint8_t { None = 0, Large64K = 1, Medium16K = 2, Small4K = 3 };

struct NvMemFifoPde {
  NvMemFifoPdeTable table;
  bool sparse = false;                                       // VER2/VER3: no table, sparse marker
  NvMemFifoNv50PageSize nv50_page = NvMemFifoNv50PageSize::Small4K;
  uint8_t nv50_table_size = 0;                               // NV50 [6:5]: 0 full, 1 a quarter, 2 an eighth, 3 a sixteenth
};

// A dual PDE: GF100 (one 64-bit word, `hi` stays 0), VER2 and VER3 PD0 (128 bits). A PD0 entry may instead be a 2 MiB PTE (`is_pte`,
// VER2/VER3), which then lives in the low quadword.
struct NvMemFifoDualPde {
  NvMemFifoPdeTable big;
  NvMemFifoPdeTable small;
  uint8_t gf100_size = 0;       // GF100 [3:2] SIZE of the big-page table: 0 full, 1 half, 2 quarter, 3 eighth
  bool sparse = false;          // GM200+ VOL_BIG with no table; VER2 VOL_BIG with aperture 0; VER3 PCF_BIG 1 with no table
  bool is_pte = false;
  NvMemFifoPte pte;             // with is_pte: the 2 MiB page
};

struct NvMemFifoEntry128 {
  uint64_t lo = 0;
  uint64_t hi = 0;
};

inline constexpr uint64_t kNvmfNv50UnusedPde = 0xdeadcafe00000000ull;   // nouveau's unused NV50 PDE (not present)
inline constexpr uint64_t kNvmfGf100LptUseSmall = 0x2;                    // GF100 LPT entry: ignore the LPT, use the SPT (GK104+)

[[nodiscard]] bool nvmf_encode_pte(const NvMemFifoChip& chip, const NvMemFifoPte& pte, uint64_t* out);
NvMemFifoPte nvmf_decode_pte(const NvMemFifoChip& chip, uint64_t entry);
// NV50 PDE, VER2 PD3-PD1, VER3 PD4-PD1. Not for GF100 (whose PDEs are all dual).
[[nodiscard]] bool nvmf_encode_pde(const NvMemFifoChip& chip, const NvMemFifoPde& pde, uint64_t* out);
NvMemFifoPde nvmf_decode_pde(const NvMemFifoChip& chip, uint64_t entry);
// GF100 PDE (hi = 0), VER2/VER3 PD0.
[[nodiscard]] bool nvmf_encode_dual_pde(const NvMemFifoChip& chip, const NvMemFifoDualPde& pde, NvMemFifoEntry128* out);
NvMemFifoDualPde nvmf_decode_dual_pde(const NvMemFifoChip& chip, NvMemFifoEntry128 entry);

// nouveau's VER3 PDE PCF per aperture (9.5.4): 2 for VRAM, 1 for system coherent, 0 for non-coherent; as {volatile_, ats_allowed}.
NvMemFifoPdeTable nvmf_ver3_default_pde(NvMemFifoAperture aperture, uint64_t address);

// MCP7x/MCP89 map "VRAM" (stolen memory) with aperture 3 and the stolen base added (9.5.1); other chips: VRAM at the offset. False if the
// sum overflows the 40-bit address field.
[[nodiscard]] bool nvmf_nv50_vram_target(const NvMemFifoChip& chip, uint64_t stolen_base, uint64_t offset, NvMemFifoAperture* aperture,
                                         uint64_t* address);

// The COMPTAGLINE of a page inside a compressed VRAM allocation (9.5.2, 9.5.3). `first` is the allocation's first tag line, `offset` the
// page's offset in the allocation, `physical` its VRAM address. GF100-GM10x: one line per big page; GM20x 64 KiB pages: one line per 128
// KiB with field bit 16 (PTE bit 60) set when physical bit 16 is (the hwref/nvgpu rule, status file); VER2: one line per 64 KiB. NV50: the
// tag of the 64 KiB page, first + (offset >> 16) x nv50_comp (one tag per 64 KiB x compression mode). Empty if it does not fit the field.
[[nodiscard]] Optional<uint32_t> nvmf_comptagline(const NvMemFifoChip& chip, uint32_t big_page_bytes, uint32_t first, uint64_t offset,
                                                 uint64_t physical, uint8_t nv50_comp = 0);

// ---- Level geometry (9.5) ----

struct NvMemFifoLevel {
  uint8_t va_shift = 0;      // lowest VA bit the index covers
  uint8_t index_bits = 0;
  uint8_t entry_bytes = 0;   // 8, or 16 for a 128-bit dual PDE
  bool dual = false;         // entries point at a big and a small table (GF100 PD, VER2/VER3 PD0)
  bool may_be_pte = false;   // VER2/VER3 PD0: an entry may map a 2 MiB page
  uint32_t table_align = 4096;
  uint64_t entries() const { return uint64_t{1} << index_bits; }
  uint64_t table_bytes() const { return entries() * entry_bytes; }
  uint64_t index(uint64_t va) const { return (va >> va_shift) & (entries() - 1); }
  uint64_t coverage() const { return uint64_t{1} << (va_shift + index_bits); }   // bytes one table of this level spans
};

struct NvMemFifoLevels {
  NvMemFifoLevel levels[6];   // root first; the last is the small-page table (4 KiB pages)
  uint8_t count = 0;
  NvMemFifoLevel big;         // the big-page table, a sibling of the last level (NV50: the 64 KiB table chosen per PDE)
  uint8_t va_bits = 0;
  uint32_t big_page_bytes = 0;
};

// The geometry of the chip's format. `big_page_bytes` is 64 or 128 KiB on GF100-GM20x (and NV50 16 KiB tables on GT215+ through
// nv50_page_shift 14 of nvmf_nv50_page_table); ignored by the other formats (64 KiB). False for a chip without an MMU or a bad size.
[[nodiscard]] bool nvmf_page_levels(const NvMemFifoChip& chip, uint32_t big_page_bytes, NvMemFifoLevels* out);
// NV50: the page table under one PDE for a page size (12, 14 on GT215+, 16) and the PDE's table size field.
[[nodiscard]] bool nvmf_nv50_page_table(const NvMemFifoChip& chip, uint8_t page_shift, uint8_t table_size, NvMemFifoLevel* out);

// ---- Kinds (9.5.5, Tables section 1) ----

enum class NvMemFifoKindStatus : uint8_t {
  Ok,
  Invalid,              // outside the table or the invalid marker: must not be mapped
  CompressionRefused,   // NV50: compression asked for where it cannot be (not VRAM, not 64 KiB pages, MCP7x, no tags)
  SystemKindRefused,    // NV50 (0x50): system memory takes only the pitch kind
};

struct NvMemFifoKindChoice {
  uint8_t kind = 0;            // the kind to write into the PTE
  bool compressed = false;     // tags must back the mapping
  uint8_t swizzle_class = 0;   // NV50 family: the VRAM allocation's bank-swizzle class (1, 2)
};

// Validates `kind` for a mapping and picks what goes into the PTE. GF100+: a compressed kind falls back to its uncompressed kind unless the
// mapping is VRAM, the page size supports compression (64 KiB and above) and tags are allocated. NV50: `nv50_comp` is the compression mode
// asked for; a request that cannot be honoured is refused, as the document says.
[[nodiscard]] NvMemFifoKindStatus nvmf_choose_kind(const NvMemFifoChip& chip, uint8_t kind, NvMemFifoAperture aperture, uint8_t page_shift,
                                                   bool tags_allocated, uint8_t nv50_comp, NvMemFifoKindChoice* out);
// Whether `kind` is a valid kind of the chip's table, and whether it is a compressed one (GF100+).
bool nvmf_kind_valid(const NvMemFifoChip& chip, uint8_t kind);
bool nvmf_kind_compressed(const NvMemFifoChip& chip, uint8_t kind);

}  // namespace hardware::nv_memfifo
