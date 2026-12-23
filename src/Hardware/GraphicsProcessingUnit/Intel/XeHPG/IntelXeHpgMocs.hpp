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

// The MOCS tables of the family (docs/Hardware/Intel/XeHPG.md 9.6): the caching behaviour a 6-bit MOCS index in surface state and in
// commands selects. DG2 / ATS-M have only the L3 (LNCF) table, 63 indices; Meteor Lake / Arrow Lake have 16 indices in both the global
// table and the L3 table, on each of the two GTs.
//
// The tables are data (mocs_table); program() writes them: the LNCF registers hold two 16-bit entries each (index 2j in bits 15:0, 2j+1 in
// 31:16) and are multicast on the primary GT, the global registers likewise; on the media GT both are plain registers at +0x380000. The
// value a command or surface state carries is mocs_field(index) = index << 1 (bit 0 is the encryption bit).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPlatform.hpp"

namespace hardware::intel_mem {
class IntelMemMcr;
}

namespace hardware::intel_xehpg {

// L3 control entry bits (9.6).
inline constexpr uint16_t kL3Esc = 1u << 0;
inline constexpr uint16_t kL3Direct = 0u << 4, kL3Uncached = 1u << 4, kL3WriteBack = 3u << 4;   // cacheability, bits 5:4
inline constexpr uint16_t kL3GlobalGo = 1u << 6;
inline constexpr uint16_t kL3Lookup = 1u << 7;
constexpr uint16_t l3_scc(uint32_t value) { return static_cast<uint16_t>((value & 7u) << 1); }   // bits 3:1
// Global control bits (Meteor Lake).
inline constexpr uint32_t kGlobalL4WriteBack = 0u << 2, kGlobalL4WriteThrough = 1u << 2, kGlobalL4Uncached = 3u << 2;   // bits 3:2
inline constexpr uint32_t kGlobalIgnorePat = 1u << 8;

struct MocsEntry {
  uint32_t global;   // the global control value (Meteor Lake; 0 on DG2, which has no global table)
  uint16_t l3;       // the L3 control entry
};

inline constexpr uint32_t kMocsTableSize = 64;   // every index a 6-bit field can name
struct MocsTable {
  MocsEntry entries[kMocsTableSize];
  uint32_t count;           // indices the platform uses (63 on DG2, 16 on Meteor Lake)
  uint32_t lncf_registers;  // LNCF registers written: ceil(count / 2)
  bool has_global;
};

// The table of a platform group (9.6). Indices beyond those the document lists take the document's "others" row (DG2: index 3, Meteor
// Lake 10-13: index 1); the index after the last used one in an LNCF register pair (63 on DG2) is filled with the same "others" value.
const MocsTable& mocs_table(Family family);

constexpr uint32_t mocs_field(uint32_t index) { return (index & 0x3Fu) << 1; }

inline constexpr uint32_t kGlobalMocsBase = 0x4000;   // + 4 * i
inline constexpr uint32_t kLncfMocsBase = 0xb020;     // + 4 * j: entries 2j (15:0) and 2j + 1 (31:16)

// The value of LNCF register j of a table.
constexpr uint32_t lncf_register_value(const MocsTable& table, uint32_t j) {
  return uint32_t{table.entries[2 * j].l3} | (uint32_t{table.entries[2 * j + 1].l3} << 16);
}

// Writes a GT's tables (multicast through `mcr`, which sends a plain write for a register that is not replicated on that GT) and reads every
// register back (steered). `media_gt` selects the media GT's copy (its IntelMemMcr runs on the media GT's uncore, which adds 0x380000).
// BadArgument for a media GT on DG2; NoWake or Dead from the register access; Invalid when a register does not read back as written.
[[nodiscard]] XeHpgStatus program_mocs(const XeHpgIdentity& identity, intel_mem::IntelMemMcr& mcr, bool media_gt);

}  // namespace hardware::intel_xehpg
