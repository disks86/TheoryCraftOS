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

// PFIFO initialization of every generation the host drives itself (docs/Hardware/Nvidia/MemoryAndFifo.md 5.4-5.9, 7.2-7.4 and 7.7-7.9):
// NV04-NV3x and NV40 (RAMHT / RAMFC / RAMRO and the per-chip NV40 RAMFC location), NV50/G84 (PMC reset toggle, channel table, empty
// runlist), GF100 (PBDMA probe, engine-to-PBDMA selection, PBDMA interrupts, USERD base), GK104-TU10x (PBDMA mask, PTOP and the
// PBDMA-to-runlist map, TU102's doorbell enable) and the GA100+ per-runlist blocks. Each function writes exactly the documented sequence.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRunlist.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoTopology.hpp"

namespace hardware::nv_memfifo {

inline constexpr uint32_t kNvmfMaxPbdmas = 32;

// NV04-NV4x (7.2, 7.3). `layout` is nvmf_pramin_layout's; `vram_bytes` is needed by NV44-class chips (their RAMFC lies in the top of
// VRAM). BadArgument for a RAMHT that is not a power of two of at least 512 entries.
[[nodiscard]] NvMemFifoWait nvmf_nv04_fifo_init(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoPraminLayout& layout,
                                                uint64_t vram_bytes);

// NV50/G84 (7.4): `runlist` is the (VRAM) buffer the empty runlist is submitted from. Timeout if the runlist update does not finish.
[[nodiscard]] NvMemFifoWait nvmf_nv50_fifo_init(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                uint64_t runlist);

// What the GF100-TU10x init found.
struct NvMemFifoPbdmas {
  uint32_t mask = 0;                         // PBDMAs present (and enabled)
  uint32_t count = 0;
  uint32_t runlists[kNvmfMaxPbdmas] = {};    // GK104+: 0x002390 + 4p, the runlists PBDMA p serves
};

// GF100 (7.7). `userd_bar1` is the BAR1 offset of the 128 x 4 KiB USERD array (4 KiB aligned). NoDevice when the PBDMA probe reads
// nothing or all-ones.
[[nodiscard]] NvMemFifoWait nvmf_gf100_fifo_init(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, uint64_t userd_bar1,
                                                 NvMemFifoPbdmas* pbdmas);

// GK104-TU10x (7.8). `userd_bar1` (GK104-GP10x only) is the BAR1 offset of the channels x 0x200 USERD array. Reads PTOP into `topology`.
[[nodiscard]] NvMemFifoWait nvmf_gk104_fifo_init(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, uint64_t userd_bar1,
                                                 NvMemFifoPbdmas* pbdmas, NvMemFifoTopology* topology);

// G84-TU10x: the non-stall interrupt (G84-GT21x 0x002140 bit 30, GF100-TU10x bit 31), enabled while fences wait on it.
[[nodiscard]] NvMemFifoWait nvmf_fifo_nonstall_enable(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, bool enable);

// ---- GA100 and later, non-GSP (5.9, 7.9) ----

struct NvMemFifoRunlistBlock {
  uint32_t base = 0;              // BAR0 address of the block
  uint32_t channels = 0;          // 1 << CHANNEL_CONFIG [3:0]
  uint32_t channel_ram = 0;       // BAR0 address of the channel RAM (one word per channel)
  uint16_t doorbell_id = 0;       // DOORBELL_CONFIG [31:16]: the runlist part of the doorbell token
  struct Pbdma {
    bool valid = false;
    uint8_t id = 0;
    uint32_t base = 0;            // BAR0 address of its registers (stride 0x800 from 0x040000)
  } pbdma[2];
  uint32_t vector[2] = {};        // INTR_VECTORID(0/1) [11:0]
};

// Reads the block's configuration and initializes it: empty runlist and runlist preempt, VIRTUAL_CHANNEL_CFG(0) PENDING_ENABLE, the
// interrupt trees (tree 0 0x000f1307, tree 1 nothing), and both interrupt registers of each PBDMA on tree 0. NoDevice for an all-ones
// configuration.
[[nodiscard]] NvMemFifoWait nvmf_ga100_runlist_init(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, uint32_t block,
                                                    NvMemFifoRunlistBlock* out);
// Reads the configuration only (no writes).
[[nodiscard]] NvMemFifoWait nvmf_ga100_runlist_read(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, uint32_t block,
                                                    NvMemFifoRunlistBlock* out);
// The copy engine's non-stall interrupt vector (0x104424 + 0x80 x instance, [11:0]) for routing (7.9 step 6). The document gives this
// register for the copy engines only.
[[nodiscard]] Optional<uint32_t> nvmf_ga100_ce_nonstall_vector(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, uint32_t instance);

}  // namespace hardware::nv_memfifo
