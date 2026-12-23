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

// What the memory and FIFO blocks of an NVIDIA GPU look like, from its chipset number (docs/Hardware/Nvidia/MemoryAndFifo.md sections 1,
// 3.5, 4.1, 5.8, 5.11, 7.2 and 16). The chipset number is decoded from PMC_BOOT_0 by the family unit (the chip documents describe it);
// this unit takes it as given. A number outside the ranges of table 1.1 is "unknown": nothing here guesses a chip the document does not
// describe.
#pragma once
#include <stdint.h>
#include "Utility/Optional.hpp"

namespace hardware::nv_memfifo {

// The rows of table 1.1.
enum class NvMemFifoGeneration : uint8_t {
  Unknown,
  Nv04,       // 0x04, 0x05
  Nv10,       // 0x10, 0x11, 0x15, 0x1a
  Nv17,       // 0x17-0x3f (NV17-NV2x/NV3x, nForce2 0x1f)
  Nv40,       // 0x40-0x4e and the IGPs 0x63, 0x67, 0x68
  Nv50,       // 0x50
  G84,        // 0x84-0xaf (G84-GT21x, MCP7x/MCP89)
  Fermi,      // 0xc0-0xd9
  Kepler,     // 0xe0-0xf1, 0x106-0x108 (GK20A 0xea)
  Maxwell,    // 0x117-0x12b
  Pascal,     // 0x130-0x13b
  Volta,      // 0x140
  Turing,     // 0x162-0x168
  Ampere,     // 0x170-0x17f and Ada 0x190-0x19f
  Hopper,     // 0x180-0x18f
  Blackwell,  // 0x1a0-0x1af (GB10x), 0x1b0-0x1bf (GB20x)
};

// The page-table format (9.5).
enum class NvMemFifoMmuFormat : uint8_t { None, Nv50, Gf100, Ver2, Ver3 };

// How the doorbell token of 5.11 is formed.
enum class NvMemFifoDoorbell : uint8_t {
  None,       // before Volta: the host writes GP_PUT and the PBDMA polls USERD
  Volta,      // GV100: USERMODE at 0x810000; the document gives no token form for it (status file, open gaps)
  Turing,     // TU102: runlist << 16 | channel
  Ampere,     // GA100 and later without GSP: runlist doorbell id << 16 | channel
  Blackwell,  // GB20x: BIT(30) | runlist << 16 | channel
};

struct NvMemFifoChip {
  uint16_t chipset = 0;
  NvMemFifoGeneration generation = NvMemFifoGeneration::Unknown;
  bool gpfifo = false;                  // NV50 and later: GPFIFO channels; before: DMA pushbuffer channels
  uint32_t channel_class = 0;           // 0x006b ... 0xca6f
  uint32_t channels = 0;                // channel ids per device; 0: read from 0x002008 (GM200+) or given by GSP-RM / the runlist block
  uint32_t first_channel = 0;           // the usable ids, inclusive (7.2, 16: the last id of NV04-NV50 is the "none" marker,
  uint32_t last_channel = 0;            // and NV50-GT21x cannot use channel 0)
  uint32_t ramfc_bytes = 0;             // NV04-NV4x: RAMFC bytes per channel (32, 32, 64, 128); from NV50 the RAMFC is in the instance block
  uint32_t instance_block_bytes = 0;    // NV50/G84 64 KiB, GF100+ 4 KiB; 0 before NV50
  uint32_t nv50_pd_offset = 0;          // NV50 0x1400, G84 family 0x200: where the MMU reads the page directory in an instance block
  uint8_t runlist_entry_bytes = 0;      // NV50/G84 4, GF100-GP10x 8, GV100+ 16; 0 before NV50
  NvMemFifoMmuFormat mmu = NvMemFifoMmuFormat::None;
  uint8_t va_bits = 32;                 // GPU virtual address bits: 32 (DMA objects), 40, 49, 57
  uint32_t pbdma_stride = 0;            // GF100-TU10x 0x2000, GA100+ 0x800; 0 before GF100
  uint32_t usermode_base = 0;           // GV100 0x810000, TU102 and GA100+ (without GSP) 0xbb0000; 0 where there is none
  NvMemFifoDoorbell doorbell = NvMemFifoDoorbell::None;
  bool runlist_per_engine = false;      // Kepler and later: runlists found through PTOP
  bool tsg = false;                     // GK110 and later: channel groups (TSG entries in the runlist)
  bool runqueue_selector = false;       // GP100+: the runlist entry chooses the PBDMA
  bool subcontexts = false;             // GV100+: the instance block carries 64 subcontext PDBs
  bool fault_buffers = false;           // GV100+: MMU faults go to fault buffers in memory, not PFIFO fault units
  bool replayable_faults = false;       // GP100+
  bool big_page_per_instance = false;   // GM200+: the instance block chooses the big page size (0x100c80 "per instance")
  bool sparse = false;                  // GM200+: sparse PTE/PDE encodings
  bool per_runlist_blocks = false;      // GA100+: runlist register blocks found through PTOP
  bool gsp_optional = false;            // TU102-AD10x: GSP-RM may own the FIFO and MMU
  bool gsp_only = false;                // GH100+: GSP-RM owns them; the host builds page tables and rings doorbells only
  bool integrated = false;              // IGP or SoC part
  bool tegra = false;                   // GK20A, GM20B, GP10B: no VRAM, no BAR2, every allocation is system memory
  bool stolen_memory = false;           // "VRAM" is system memory set aside by the firmware (NV1A/NV1F, NV4x IGPs, MCP77/79/89)
  bool host_bridge_vram = false;        // NV1A/NV1F: the stolen size is in the host bridge's PCI configuration (9.1)
  bool nv44_class = false;              // NV44-class NV4x (7.3, 9.3): 0x44, 0x46, 0x4a, 0x4c, 0x4e, 0x63, 0x67, 0x68
  uint8_t system_noncoherent_aperture = 3;   // the PTE aperture value for non-coherent system memory: 0 on GM20B and GP10B (9.5.2)

  bool known() const { return generation != NvMemFifoGeneration::Unknown; }
  bool at_least(NvMemFifoGeneration g) const { return static_cast<uint8_t>(generation) >= static_cast<uint8_t>(g); }
  bool has_bar2() const { return generation >= NvMemFifoGeneration::Nv40 && !tegra; }
  // Whether channel id `id` may be allocated (7.2, 16).
  bool channel_usable(uint32_t id) const { return known() && id >= first_channel && id <= last_channel; }
};

// The description of `chipset`; false (and `out` left Unknown) for a number table 1.1 does not cover.
[[nodiscard]] bool nvmf_describe_chip(uint16_t chipset, NvMemFifoChip* out);

const char* nvmf_generation_name(NvMemFifoGeneration generation);

// The PCI resource index of the BAR that maps instance memory (nouveau's "BAR2", 4.1): it follows BAR0 and BAR1, each of which takes two
// resource slots when it is 64-bit. Empty on chips that have none (NV04-NV3x, Tegra).
[[nodiscard]] Optional<uint8_t> nvmf_instance_bar_resource(const NvMemFifoChip& chip, bool bar0_64bit, bool bar1_64bit);

// The doorbell token of 5.11 for a channel; empty where the chip has no doorbell or the document gives no token form (GV100).
// `runlist` is the runlist id (TU102, GB20x) or the runlist block's doorbell id (+0x008 [31:16], GA100+).
[[nodiscard]] Optional<uint32_t> nvmf_doorbell_token(const NvMemFifoChip& chip, uint32_t runlist, uint32_t channel);

}  // namespace hardware::nv_memfifo
