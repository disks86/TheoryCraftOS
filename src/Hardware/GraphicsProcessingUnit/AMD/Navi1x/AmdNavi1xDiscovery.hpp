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

// The IP layout of a Navi 1x device (docs/Hardware/AMD/Navi1x.md 1.3, 5.1, 5.2 and 7.1 step 1): the IP discovery table read through
// amd_core (load_discovery: from the top of VRAM, or a firmware-file override) and checked against what this unit was written for, or,
// on a Cyan Skillfish without a table (not the "2" variant), the fixed versions of 1.3 and the segment bases of 5.1.
//
// The unit's register offsets are generated as absolute MMIO offsets from the 5.1 bases (AmdNavi1xRegisters.hpp). A table is therefore
// accepted only when every segment the generated tables use has exactly the 5.1 base, the GC version is the chip's, and every other block
// has the major and minor version of 1.3 (the code paths test only those, 1.3 notes 3 to 5); a revision that differs from 1.3 is
// reported in `revision_differs` and accepted. SDMA uses the GC bases (5.2): both SDMA instances must list them.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscoveryLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xChip.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_navi1x {

// The blocks of the layout (1.3 rows the unit reads).
enum class Block : uint8_t { kGc, kSdma0, kSdma1, kMmhub, kAthub, kOsssys, kHdp, kNbio, kMp0, kMp1, kThm, kSmuio, kVcn, kDcn, kCount };
inline constexpr uint32_t kBlockCount = static_cast<uint32_t>(Block::kCount);
inline constexpr uint32_t kLayoutSegments = 8;   // bases kept per block (amd_core keeps 8 per entry)

enum class LayoutSource : uint8_t { kNone, kDiscoveryTable, kFixed };

struct BlockLayout {
  bool present = false;
  IpVersion version;
  uint8_t base_count = 0;
  uint32_t base[kLayoutSegments] = {};   // segment bases, dword indices
};

struct IpLayout {
  LayoutSource source = LayoutSource::kNone;
  BlockLayout block[kBlockCount];
  uint32_t revision_differs = 0;    // bit per Block: the table's revision is not the one 1.3 gives (accepted, 1.3 notes 3 to 5)
  amd_core::GcInfo gc_info;         // the table's GC information (present = false on the fixed layout)
  amd_core::HarvestState harvest;   // the table's harvest rules (all zero on the fixed layout)

  const BlockLayout& operator[](Block b) const { return block[static_cast<uint32_t>(b)]; }
  BlockLayout& operator[](Block b) { return block[static_cast<uint32_t>(b)]; }
  // The dword base of `segment` of a block; false when the block is absent or lists no such segment.
  [[nodiscard]] bool segment_base(Block b, uint8_t segment, uint32_t* out) const;
  uint32_t sdma_instances() const { return uint32_t{(*this)[Block::kSdma0].present} + uint32_t{(*this)[Block::kSdma1].present}; }
};

enum class DiscoveryStatus : uint8_t {
  kOk,
  kLoadFailed,        // amd_core could not get or parse the table (`load` says why)
  kBlockMissing,      // a block the unit drives is not in the table (`block`)
  kVersionMismatch,   // GC is not the chip's, or another block's major.minor is not 1.3's (`block`, `expected`, `found` encoded versions)
  kBaseMismatch,      // a segment the generated registers use has another base (`block`, `segment`, `expected`, `found`)
  kNotNavi1x,         // the PCI device is not in 1.1
};
const char* discovery_status_name(DiscoveryStatus status);

struct DiscoveryReport {
  DiscoveryStatus status = DiscoveryStatus::kOk;
  amd_core::DiscoveryLoadResult load;
  Block block = Block::kCount;
  uint8_t segment = 0;
  uint32_t expected = 0, found = 0;
};

// The fixed layout of 7.1 step 1 (Cyan Skillfish without a table): the 1.3 versions, the 5.1 bases (the generated tables' segment lists),
// two SDMA instances on the GC bases, no display block, VCN present. Usable for any chip; only Cyan Skillfish non-"2" needs it.
void fixed_layout(const ChipInfo& chip, IpLayout* out);

// Checks a parsed table against the chip (pure: no device access). On success `out` holds the table's versions and bases; on failure
// `out` is reset and the report names the first rule broken.
[[nodiscard]] DiscoveryReport check_discovery_table(const ChipInfo& chip, const amd_core::DiscoveryTable& table,
                                                    const amd_core::PciIdentity& identity, IpLayout* out);

struct DiscoverInputs {
  amd_core::PciIdentity identity;              // vendor 0x1002, the device, its PCI revision and class
  bool virtual_function = false;               // a Navi 12 VF: the PSP is not polled, the size comes from RCC_HW_DEBUG if needed
  driver::IFirmwareSource* firmware = nullptr; // the per-chip and forced override files (null: the binary in the device is used)
  bool forced_override = false;
  driver::IRegisterSpace* aperture = nullptr;  // the frame-buffer BAR (null: MM_INDEX only)
};

// 7.1 step 1: the chip's layout. A device with a table (every discrete chip, Cyan Skillfish "2") reads it through amd_core and checks it;
// Cyan Skillfish non-"2" gets fixed_layout() without touching the device. `binary` keeps the table's bytes, `table` the parsed form
// (large: keep both as members).
[[nodiscard]] DiscoveryReport discover(amd_core::AmdCoreMmio& mmio, const DiscoverInputs& inputs, ByteBuffer& binary,
                                       amd_core::DiscoveryTable& table, IpLayout* out);

}  // namespace hardware::amd_navi1x
