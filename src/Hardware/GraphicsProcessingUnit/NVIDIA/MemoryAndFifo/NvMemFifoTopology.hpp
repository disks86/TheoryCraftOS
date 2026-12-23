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

// PTOP device information (docs/Hardware/Nvidia/MemoryAndFifo.md 5.10): the record chains of GK104-TU10x (64 words at 0x022700, DATA /
// ENUM / TYPE words) and of GA100 and later (0x0224fc >> 20 words at 0x022800, three positional words per record), decoded into one
// engine list. The decoder takes the words as untrusted input: a chain that runs off the end of the table is reported, never read past.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_memfifo {

inline constexpr uint32_t kNvmfPtopGk104 = 0x022700;
inline constexpr uint32_t kNvmfPtopGk104Words = 64;
inline constexpr uint32_t kNvmfPtopGa100Count = 0x0224fc;
inline constexpr uint32_t kNvmfPtopGa100 = 0x022800;
inline constexpr uint32_t kNvmfPtopMaxWords = 256;   // GA100+: a larger count is refused (an all-ones read gives 4095)
inline constexpr uint32_t kNvmfPtopMaxEngines = 64;

// Engine types of 5.10.
inline constexpr uint32_t kNvmfEngineGr = 0x00, kNvmfEngineCe0 = 0x01, kNvmfEngineCe1 = 0x02, kNvmfEngineCe2 = 0x03,
                          kNvmfEngineMspdec = 0x08, kNvmfEngineMsppp = 0x09, kNvmfEngineMsvld = 0x0a, kNvmfEngineMsenc = 0x0b,
                          kNvmfEngineVic = 0x0c, kNvmfEngineSec2 = 0x0d, kNvmfEngineNvenc0 = 0x0e, kNvmfEngineNvenc1 = 0x0f,
                          kNvmfEngineNvdec = 0x10, kNvmfEngineIoctrl = 0x12, kNvmfEngineCe = 0x13, kNvmfEngineGsp = 0x14,
                          kNvmfEngineNvjpg = 0x15, kNvmfEngineOfa = 0x16, kNvmfEngineFla = 0x17;

struct NvMemFifoEngine {
  uint32_t type = 0;
  bool has_type = false;
  bool recognized = false;        // a type of 5.10 for this generation (GA100+: only the ten types nouveau knows)
  uint8_t instance = 0;
  bool has_fault_id = false;
  uint8_t fault_id = 0;           // MMU fault id ([9:3] GK104, [6:0] GA100)
  uint32_t mmio_base = 0;         // 0: none given
  bool has_engine_id = false;
  uint8_t engine_id = 0;          // GK104: PFIFO engine id; GA100: the engine's index within its runlist ([1:0])
  bool has_runlist = false;
  uint8_t runlist = 0;            // GK104-TU10x
  bool has_interrupt = false;
  uint8_t interrupt = 0;          // GK104-TU10x: PMC interrupt bit
  bool has_reset = false;
  uint8_t reset = 0;              // reset bit (GK104) or reset id (GA100)
  uint32_t runlist_block = 0;     // GA100+: BAR0 address of the runlist register block (5.9); 0: none
};

struct NvMemFifoTopology {
  NvMemFifoEngine engines[kNvmfPtopMaxEngines];
  uint32_t count = 0;
  bool truncated = false;         // the last record's chain ran past the end of the table (that record is dropped)
};

// Decodes `words` in the chip's format. False when the chip has no PTOP (before Kepler, GSP-RM-only chips: their engine list comes from
// GSP-RM), when there are more records than kNvmfPtopMaxEngines, or when the table is truncated; complete records are kept either way.
[[nodiscard]] bool nvmf_ptop_decode(const NvMemFifoChip& chip, ArrayView<const uint32_t> words, NvMemFifoTopology* out);
// Reads the table from BAR0 and decodes it. GA100+ read the word count first; a count above kNvmfPtopMaxWords is refused.
[[nodiscard]] bool nvmf_ptop_read(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, NvMemFifoTopology* out);

// The name of an engine type ("GR", "CE0", ...), or null for one the generation does not have.
const char* nvmf_engine_type_name(const NvMemFifoChip& chip, uint32_t type);

// The first engine of `type` and `instance`, or null.
const NvMemFifoEngine* nvmf_ptop_find(const NvMemFifoTopology& topology, uint32_t type, uint8_t instance);

}  // namespace hardware::nv_memfifo
