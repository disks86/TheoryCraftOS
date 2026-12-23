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

// The memory regions of an Xe2/Xe3 device (docs/Hardware/Intel/Xe2Xe3.md 9.1, 7.1 steps 6, 15 and 16): local memory of a discrete
// tile and where its flat CCS area begins, and the stolen memory of discrete and integrated parts with the WOPCM at its top.
//
// The probes only read registers. Replicated registers (the flat-CCS range at 0x8800) are read through IXe2SteeredRead, which the
// steering code implements (6.3); the caller holds the primary GT's forcewake well for them.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Mmio.hpp"

namespace hardware::intel_xe2 {

// A steered read of a replicated register (6.3 step 2).
class IXe2SteeredRead {
 public:
  virtual uint32_t read_steered(Gt gt, uint32_t offset) = 0;

 protected:
  ~IXe2SteeredRead() = default;
};

inline constexpr uint64_t kMiB = uint64_t{1} << 20;
inline constexpr uint64_t kGiB = uint64_t{1} << 30;
inline constexpr uint64_t kGttStolenBytes = 8 * kMiB;   // the first 8 MiB above GSMBASE hold the GTT (integrated)

enum class MemoryStatus : uint8_t {
  Ok,
  Dead,                      // a register read all-ones
  NotInitialised,            // GU_CNTL bit 7 clear: the firmware has not trained local memory (7.1 step 6)
  BadTileRange,              // SG_TILE_ADDR_RANGE gives an empty tile
  FirmwareError,             // the flat-CCS area is not inside the tile and below GSMBASE (9.1)
  NoStolen,                  // no usable stolen memory (GGC says none, an invalid code, or it does not fit): not an error
  BadWopcm,                  // an invalid WOPCM size code: the driver gives up on stolen memory
  BadStolenBase,             // DSMBASE outside the tile, or the WOPCM does not fit
};
const char* memory_status_name(MemoryStatus status);

// 7.1 step 6: GU_CNTL (0x101010) bit 7.
[[nodiscard]] bool local_memory_initialised(IntelXe2Mmio& mmio);

struct Xe2LocalMemory {
  uint64_t tile_offset = 0;       // device physical address of the tile's memory
  uint64_t tile_size = 0;
  bool flat_ccs = false;          // the platform has it and the firmware left it enabled (7.1 step 15)
  uint64_t flat_ccs_base = 0;     // device physical address where the CCS area starts (when flat_ccs)
  uint64_t usable_size = 0;       // from the tile offset to the CCS area, or to GSMBASE without flat CCS
  uint64_t cpu_visible_size = 0;  // the part under BAR 2
  bool small_bar = false;         // BAR 2 is smaller than the usable memory
};

// 9.1 "Local memory (discrete)" for tile `tile` (0 on every platform here). `bar2_size` is the size of BAR 2.
[[nodiscard]] MemoryStatus probe_local_memory(IntelXe2Mmio& mmio, IXe2SteeredRead& steered, const Xe2Identity& identity, uint32_t tile,
                                              uint64_t bar2_size, Xe2LocalMemory* out);

// The pure computation behind probe_local_memory, from the values read.
struct LocalMemoryInputs {
  uint32_t tile_addr_range = 0;   // SG_TILE_ADDR_RANGE(t)
  bool platform_flat_ccs = false;
  uint32_t ccs_lower = 0;         // XE2_FLAT_CCS_BASE_RANGE_LOWER (steered)
  uint32_t ccs_upper = 0;         // XE2_FLAT_CCS_BASE_RANGE_UPPER (steered)
  uint16_t node_mask = 0;         // MIRROR_FUSE3 bits 31:16
  uint64_t gsmbase = 0;
  uint64_t bar2_size = 0;
};
[[nodiscard]] MemoryStatus compute_local_memory(const LocalMemoryInputs& in, Xe2LocalMemory* out);

// --- stolen memory

// STOLEN_RESERVED bits 9:7: 1, 2, 4, 8, -, 16, 32 MiB; false for an invalid code.
[[nodiscard]] bool decode_wopcm_size(uint32_t code, uint64_t* bytes);
// GGC bits 15:8 (integrated): 0 to 4 x 32 MiB, 0xF0 to 0xFE: (code - 0xEF) x 4 MiB; 0 for any other code (no stolen memory).
uint64_t decode_ggc_stolen_size(uint32_t gms_code);

struct Xe2Stolen {
  uint64_t base = 0;              // discrete: offset from the tile's start; integrated: offset from GSMBASE (8 MiB)
  uint64_t size = 0;              // usable bytes (WOPCM excluded)
  uint64_t wopcm_size = 0;
  bool cpu_visible = false;       // reachable through BAR 2 at `bar2_offset`
  uint64_t bar2_offset = 0;
  bool truncated_by_psmi = false; // workaround 14019821291 cut it short
};

// 9.1 discrete: from DSMBASE, the tile and the WOPCM size. NoStolen when the area does not exist.
[[nodiscard]] MemoryStatus probe_stolen_discrete(IntelXe2Mmio& mmio, const Xe2LocalMemory& local, uint64_t bar2_size, Xe2Stolen* out);
// 9.1 integrated: GGC, the WOPCM, workaround 14019821291 (media 13.00 to 20.00) with GSCPSMI_BASE on the media GT. `bar2_base` is
// BAR 2's bus address and `bar2_size` its size.
[[nodiscard]] MemoryStatus probe_stolen_integrated(IntelXe2Mmio& mmio, const Xe2Identity& identity, uint64_t bar2_base,
                                                   uint64_t bar2_size, Xe2Stolen* out);

}  // namespace hardware::intel_xe2
