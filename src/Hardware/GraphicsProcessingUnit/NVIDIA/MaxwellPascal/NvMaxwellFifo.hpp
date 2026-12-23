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

// PFIFO bring-up of Maxwell and Pascal (docs/Hardware/Nvidia/MaxwellPascal.md sections 5.3, 5.8, 7.7, 14.3): the channel count, the
// PBDMA and interrupt set-up of 7.7 (MemoryAndFifo's GK104-class sequence, nvmf_gk104_fifo_init, which writes the steps in the document's
// order: PBDMA mask or GM107's 0x000204 probe, 0x002a04, each PBDMA's six writes with the 0x000f4240 timeout, PTOP, the USERD base 0x002254,
// 0x002100 / 0x002140), with this unit's checks around it, and the engine list built from PTOP: GR, the copy engines (Maxwell types 1-3,
// Pascal type 0x13 with its instance), NVDEC, NVENC and SEC2 with their runlist, host engine number, PMC interrupt and reset bits, MMU
// fault ID and falcon base, checked against the fixed units of 5.1 and 14.3 and, on Pascal, against NVIDIA's gp100-msi-intr.txt bits.
//
//   NvMaxwellFifoInfo fifo;
//   s = nvmaxwell_fifo_channels(chip, bar0, &channels);           // to size USERD (channels x 0x200, in VRAM, mapped through BAR1)
//   ... allocate and map USERD ...
//   s = nvmaxwell_fifo_init(chip, bar0, setup, &fifo);            // 7.7 steps 1-6
//   irq.allow(0, reg::kIntrPfifo);                                 // 7.7 step 7 (NvMaxwellInterrupts)
//
// Not synchronized: the device runs this once in its bring-up order, before any channel exists.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoTopology.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_maxwell {

inline constexpr uint32_t kFifoChannelsGm107 = 2048;    // 5.8: GM107 has no channel count register
inline constexpr uint32_t kFifoMaxChannels = 4096;      // channel IDs are 12-bit fields (0x002634, 0x040120, runlist entries)
inline constexpr uint32_t kFifoUserdBytes = 0x200;      // per channel (7.7 step 5, 10.4)
inline constexpr uint32_t kFifoMaxPbdmas = 32;
inline constexpr uint32_t kFifoMaxEngines = 16;
inline constexpr uint32_t kFifoIntrEnableAll = 0x7fffffff;   // 7.7 step 6 (bit 31, non-stall, only on demand)

enum class NvMaxwellEngineKind : uint8_t { Gr, Ce, Nvdec, Nvenc, Sec2 };
const char* nvmaxwell_engine_kind_name(NvMaxwellEngineKind kind);

struct NvMaxwellEngine {
  NvMaxwellEngineKind kind = NvMaxwellEngineKind::Gr;
  uint8_t instance = 0;        // CE n, NVENC n, NVDEC n
  uint8_t engine_id = 0;       // the host engine number (engine status 0x002640 + 8 * id, fault/kill 0x002a30 + 4 * id)
  uint8_t runlist = 0;
  bool has_interrupt = false;
  uint8_t interrupt = 0;       // the PMC_INTR bit
  bool has_reset = false;
  uint8_t reset = 0;           // the PMC_ENABLE bit
  bool has_fault_id = false;
  uint8_t fault_id = 0;        // the MMU fault unit (14.3)
  uint32_t falcon_base = 0;    // DATA word address (SEC2, NVDEC, NVENC); 0 when PTOP gives none
  bool interrupt_expected = true;   // Pascal: the bit gp100-msi-intr.txt assigns to this engine (always true before Pascal)
  uint32_t reset_mask() const { return has_reset ? 1u << reset : 0u; }
};

struct NvMaxwellFifoInfo {
  uint32_t pbdma_mask = 0;
  uint32_t pbdma_count = 0;
  uint32_t pbdma_runlists[kFifoMaxPbdmas] = {};   // 0x002390 + 4p: the runlists PBDMA p serves
  uint32_t channels = 0;
  NvMaxwellEngine engines[kFifoMaxEngines];
  uint32_t engine_count = 0;
  uint8_t engine_bits[kFifoMaxEngines] = {};      // per engine: its PMC_INTR bit, 0xff without one (for nvmaxwell_decode_pending)
  uint32_t unexpected_interrupts = 0;             // bit i: engine i's PTOP bit is not the one gp100-msi-intr.txt names (its PTOP bit is used)
  uint32_t unfused_ce = 0;                        // CE instances PTOP lists that the fuses of 7.2 report absent (they are kept)
  uint32_t ignored_records = 0;                   // PTOP records of other engine types (MSPDEC, IOCTRL, ...), ignored as 5.3 says
  uint64_t userd_bar1 = 0;
  const NvMaxwellEngine* find(NvMaxwellEngineKind kind, uint8_t instance) const;
  ArrayView<const uint8_t> interrupt_bits() const { return ArrayView<const uint8_t>(engine_bits, engine_count); }
};

// 7.7 step 1: GM107/GM108 2048; GM200 and later 0x002008. BadTopology for 0 or more than 4096, DeviceLost / PrivError for a dead read.
[[nodiscard]] NvMaxwellStatus nvmaxwell_fifo_channels(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, uint32_t* out);

// The engine list of a decoded PTOP (5.3). `ce_fused` is the copy-engine mask after the fuses (NvMaxwellEngines::ce_mask). BadTopology
// when GR is missing or lacks its runlist, engine number, interrupt, reset bit or fault ID; when a kept engine lacks its runlist or
// engine number; when SEC2 is missing (or has no falcon base) on GP102..GP108; when two engines share an engine number, interrupt bit,
// reset bit or fault ID; when an interrupt bit is one of a fixed unit of 5.1 or a fault ID one of the fixed fault units of 14.3; when
// more than kFifoMaxEngines engines are listed; or when the table was truncated.
[[nodiscard]] NvMaxwellStatus nvmaxwell_fifo_engines(const NvMaxwellChip& chip, const nv_memfifo::NvMemFifoTopology& topology, uint8_t ce_fused,
                                                     NvMaxwellFifoInfo* out);

struct NvMaxwellFifoSetup {
  uint64_t userd_bar1 = 0;    // BAR1 offset of the USERD array (4 KiB aligned), channels x 0x200 bytes
  uint64_t bar1_bytes = 0;    // the BAR1 aperture the array must fit in
  uint8_t ce_fused = 0;       // NvMaxwellEngines::ce_mask
};

// 7.7 steps 1-6. BadArgument for a misplaced USERD array; DeviceLost / PrivError for a dead read anywhere in the sequence; BadTopology
// for a PBDMA count of 0, a PTOP the decoder refuses or an engine list nvmaxwell_fifo_engines refuses. On any failure after the
// sequence began, the PFIFO interrupt enable (0x002140) is written 0, so nothing is left enabled.
[[nodiscard]] NvMaxwellStatus nvmaxwell_fifo_init(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, const NvMaxwellFifoSetup& setup,
                                                  NvMaxwellFifoInfo* out);

}  // namespace hardware::nv_maxwell
