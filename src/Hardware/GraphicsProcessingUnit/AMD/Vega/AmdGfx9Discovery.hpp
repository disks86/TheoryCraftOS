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

// Renoir and Green Sardine are identified through the on-chip IP discovery table only (Vega.md 1.3, 18 step 1). This file checks a parsed
// table (AmdgpuCore's parse_discovery / load_discovery) against what Vega.md expects of those chips before the unit uses its fixed
// register bases: the segment bases of 4.2 (the renoir_ip_offset.h table) for every block the unit and its dependencies address, the GC
// version 9.3.0 that makes the chip a GFX9 Renoir, and the other IP versions of 1.3.
//
// Decision D35 (status file): a base that differs, a block that is missing or lists fewer segments than 4.2, or a GC version other than
// 9.3.0 refuses the device (the unit's register addresses would be wrong). The other versions of 1.3 are "derived" for these chips (1.3:
// by elimination from the reference driver's dispatch lists), so a difference there is reported in `version_mismatches` and does not
// refuse the device.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Chip.hpp"

namespace hardware::amd_gfx9 {

// One block of the 4.2 Renoir table: the driver slot, the instance and its expected segment bases (dword units).
struct ExpectedBlock {
  amd_core::Ip ip;
  uint8_t instance;
  uint8_t segment_count;
  uint32_t segment[5];
};

// The blocks of the 4.2 Renoir / Green Sardine table that this unit and its dependencies address (GC, SDMA0, MMHUB, ATHUB, HDP, OSSSYS,
// NBIF0 as the NBIO slot, MP0, MP1, SMUIO, THM, CLK, DF, UMC 0 and 1, UVD (VCN 2.2), DMU (DCN 2.1), ISP).
ArrayView<const ExpectedBlock> renoir_expected_blocks();

enum class DiscoveryCheckError : uint8_t {
  kNone,
  kNotDiscoveryChip,   // the chip takes its bases from 4.2's fixed tables (only Renoir and Green Sardine are checked)
  kInvalidTable,       // the table was not parsed successfully
  kMissingBlock,       // a block of renoir_expected_blocks() is not in the table
  kTooFewSegments,     // the entry lists fewer base addresses than 4.2
  kBaseMismatch,       // a segment base differs from 4.2
  kWrongGc,            // the GC entry is not 9.3.0
};
const char* discovery_check_error_name(DiscoveryCheckError error);

// The IpVersions fields of 1.3 a discovery table may contradict (bits of DiscoveryCheck::version_mismatches).
enum class CheckedVersion : uint8_t { kSdma, kMmhub, kAthub, kOsssys, kHdp, kNbio, kMp0, kMp1 };
constexpr uint32_t version_bit(CheckedVersion v) { return 1u << static_cast<uint32_t>(v); }

struct DiscoveryCheck {
  DiscoveryCheckError error = DiscoveryCheckError::kNone;
  // Where the first refusal was found.
  amd_core::Ip ip = amd_core::Ip::kGc;
  uint8_t instance = 0;
  uint8_t segment = 0;
  uint32_t expected = 0, found = 0;
  // The 1.3 versions the table disagrees with (version_bit()); not a refusal.
  uint32_t version_mismatches = 0;
  // SDMA instances the table lists (1.3: one on these chips).
  uint32_t sdma_instances = 0;
  bool ok() const { return error == DiscoveryCheckError::kNone; }
};

// Checks `table` for `chip` (Renoir or Green Sardine) as described at the top of this file.
[[nodiscard]] DiscoveryCheck check_discovery(const amd_core::DiscoveryTable& table, Chip chip);

}  // namespace hardware::amd_gfx9
