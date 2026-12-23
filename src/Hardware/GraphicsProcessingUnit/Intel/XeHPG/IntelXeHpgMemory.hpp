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

// The memory regions of the family (docs/Hardware/Intel/XeHPG.md 3.1, 4.1, 9.1, 9.2): local memory and the flat-CCS base on DG2 and
// ATS-M, stolen memory and the WOPCM on both platform groups, and what of them the CPU reaches through BAR 2.
//
// DG2 / ATS-M local memory, from the bottom: usable memory [0, ccs_base), the flat-CCS store, the GGTT store (GSM), stolen memory (DSM),
// the WOPCM at the very top. Everything is an offset into local memory ("device address", the form page-table entries take with the
// device-memory bit, 4.4). Meteor Lake / Arrow Lake: stolen memory is system RAM set aside by firmware, reached at BAR 2 + 8 MiB.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPlatform.hpp"

namespace hardware::intel_mem {
class IntelMemMcr;
class IntelMemUncore;
}

namespace hardware::intel_xehpg {

inline constexpr uint64_t kMiB = 1024ull * 1024, kGiB = 1024ull * kMiB;
inline constexpr uint64_t kFlatCcsUnit = 64 * 1024;      // XEHP_FLAT_CCS_BASE_ADDR bits 31:8 count 64 KiB (9.1 step 3)
inline constexpr uint64_t kIntegratedStolenOffset = 8 * kMiB;   // Meteor Lake: stolen memory starts at BAR 2 + 8 MiB (4.1, 9.2)

// 9.2: the WOPCM size of STOLEN_RESERVED bits 9:7: 0 to 3 = 1, 2, 4, 8 MiB; 5 = 16, 6 = 32 MiB. Invalid for 4 and 7.
[[nodiscard]] XeHpgStatus decode_wopcm(uint64_t stolen_reserved, uint64_t* bytes);
// 9.2 Meteor Lake: GGC bits 15:8 (GMS): 0 to 4 = GMS * 32 MiB, 0xf0 to 0xfe = (GMS - 0xf0 + 1) * 4 MiB. Invalid otherwise.
[[nodiscard]] XeHpgStatus decode_gms(uint32_t ggc, uint64_t* bytes);

struct LocalMemoryLayout {
  uint64_t physical_bytes = 0;     // the tile's size (SG_TILE_ADDR_RANGE(0) bits 17:8, GiB)
  uint64_t tile_offset = 0;        // bits 7:1, GiB (0 on single-tile parts)
  uint64_t ccs_base = 0;           // the flat-CCS store starts here (an offset into local memory)
  uint64_t usable_bytes = 0;       // [0, ccs_base)
  uint64_t gsm_base = 0;           // the GGTT store (GSMBASE minus the tile offset)
  uint64_t stolen_base = 0;        // DSMBASE bits 63:20 minus the tile offset
  uint64_t stolen_bytes = 0;       // physical - stolen_base - wopcm, rounded down to 1 MiB
  uint64_t wopcm_bytes = 0;
  uint64_t bar2_bytes = 0;         // the length of BAR 2
  uint64_t cpu_visible_bytes = 0;  // min(BAR 2, usable): only [0, cpu_visible_bytes) can be mapped by the CPU (9.1 step 5)
  bool small_bar = false;          // BAR 2 is smaller than the usable memory
  bool stolen_cpu_visible = false; // stolen memory lies inside BAR 2
  uint64_t flat_ccs_bytes() const { return gsm_base - ccs_base; }
};

// 9.1 and 9.2 for DG2 / ATS-M. `bar0` gives the SoC registers (GU_CNTL, SG_TILE_ADDR_RANGE, DSMBASE, GSMBASE, STOLEN_RESERVED); the flat-CCS
// base is read through `mcr` (an MCR register in the GT forcewake domain). Unsupported on the integrated parts; LocalMemoryNotReady if
// GU_CNTL bit 7 is clear; Dead on all-ones; Invalid when the regions do not nest as 3.1 describes (CCS base, then GSM, then DSM, then the
// WOPCM, all inside the tile) or a region is empty.
[[nodiscard]] XeHpgStatus probe_local_memory(const XeHpgIdentity& identity, driver::IRegisterSpace& bar0, intel_mem::IntelMemMcr& mcr,
                                             uint64_t bar2_bytes, LocalMemoryLayout* out);

struct IntegratedStolenLayout {
  uint64_t bar2_offset = kIntegratedStolenOffset;   // where stolen memory starts in BAR 2
  uint64_t bytes = 0;              // after the WOPCM and the GSC PSMI clip
  uint64_t gms_bytes = 0;          // as GGC says
  uint64_t wopcm_bytes = 0;
  bool clipped_by_psmi = false;    // Wa_14019821291
  uint64_t psmi_base = 0;
  bool cpu_visible = false;        // the whole range lies inside BAR 2
  // 9.2 step 6: the address a GPU page-table entry holds for stolen offset `offset` (with the device-memory bit set in the entry).
  uint64_t device_address(uint64_t offset) const { return bar2_offset + offset; }
};

// 9.2 for Meteor Lake / Arrow Lake. `bar0` gives GGC and STOLEN_RESERVED; `media` is the media GT's uncore for GSCPSMI_BASE (0x880c, 64 bit,
// low 6 bits ignored; read at 0x38880c). `bar2_base` and `bar2_bytes` are the bus address and length of BAR 2: the PSMI base is compared
// against the stolen range as the CPU sees it there [bar2_base + 8 MiB, + size). Unsupported on DG2; Invalid if GGC bits 7:6 are not 3 or
// a size code is reserved, or the WOPCM is larger than stolen memory; Dead on all-ones; NoWake if the media GT does not wake.
[[nodiscard]] XeHpgStatus probe_integrated_stolen(const XeHpgIdentity& identity, driver::IRegisterSpace& bar0, intel_mem::IntelMemUncore* media,
                                                  uint64_t bar2_base, uint64_t bar2_bytes, IntegratedStolenLayout* out);

}  // namespace hardware::intel_xehpg
