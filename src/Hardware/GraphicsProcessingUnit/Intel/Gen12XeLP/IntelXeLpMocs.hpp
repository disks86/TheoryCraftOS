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

// The memory-object control state (MOCS) tables of docs/Hardware/Intel/Gen12XeLP.md section 9.5: 64 entries, each a global control value
// (GLOBAL_MOCS, 0x4000 + 4 i, LLC/eLLC control for every engine) and a 16-bit L3 control value (two per LNCFCMOCS register, 0xb020 + 4 (i / 2),
// even index in bits 15:0). The values come from the generated tables (IntelXeLpTables.hpp); every unlisted index takes the "unused" entry's
// value. Programmed at GT initialization and after every reset; the indices are ABI (section 17).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_xelp {

struct XeLpMocsTable {
  static constexpr uint32_t kEntries = 64;
  static constexpr uint32_t kL3Registers = kEntries / 2;
  uint32_t global[kEntries] = {};
  uint16_t l3[kEntries] = {};
  uint8_t uncached = 3;     // the index the kernel programs into CMD_CCTL and BLIT_CCTL (3; 1 on DG1)
  uint8_t unused = 2;       // the index whose value the unlisted indices take

  // The LNCFCMOCS register value i: entries 2i (bits 15:0) and 2i + 1 (bits 31:16).
  uint32_t l3_register(uint32_t i) const {
    return i < kL3Registers ? (uint32_t{l3[2 * i]} | (uint32_t{l3[2 * i + 1]} << 16)) : 0;
  }
};

// The table of a part (9.5): Tiger Lake / Rocket Lake, Alder Lake / Raptor Lake, or DG1.
XeLpMocsTable mocs_table(MocsTableKind kind);

// The indices user-mode drivers use (9.5, Mesa), for the facts reported upward. Render targets, textures and constant buffers use 48 on
// TGL/RKL/ADL/RPL (`data_port`); the document names no such index for DG1, where it is the internal one.
struct XeLpMocsUsage {
  uint8_t internal, displayable, uncached, data_port;
};
XeLpMocsUsage mocs_usage(MocsTableKind kind);

// Writes the 64 global registers in index order, then the 32 LNCFCMOCS registers in order (9.5 "Programming"). NoWake if a well could not
// be woken (the writes before it were made).
[[nodiscard]] intel_mem::MemStatus program_mocs(intel_mem::IntelMemUncore& uncore, const XeLpMocsTable& table);
// Reads every register back. Invalid at the first that differs (`*first_bad` gets its offset), Dead if one reads all-ones.
[[nodiscard]] intel_mem::MemStatus verify_mocs(intel_mem::IntelMemUncore& uncore, const XeLpMocsTable& table, uint32_t* first_bad = nullptr);

}  // namespace hardware::intel_xelp
