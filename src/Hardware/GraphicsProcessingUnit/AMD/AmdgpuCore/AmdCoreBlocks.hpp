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

// The IP block list of a discovery-based device (docs/Hardware/AMD/AmdgpuCore.md 1.4, AmdgpuCore.IpBlocks.md "IP version to
// implementation"): which implementation serves each block, chosen by the version the discovery table gives, in the order the blocks are
// added and brought up: COMMON, GMC, IH and PSP (PSP first on a VF), SMC when the PSP loads firmware, display, GFX, SDMA, RAS, SMC when
// firmware is loaded directly or through the RLC back door, the multimedia blocks (UVD/VCE or VCN/JPEG), MES, VPE, UMSCH_MM, ISP,
// UALINK.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFirmware.hpp"

namespace hardware::amd_core {

struct BlockEntry {
  BlockGroup group = BlockGroup::kCommon;
  Ip ip = Ip::kGc;             // the IP whose version chose the implementation
  IpVersion version;
  const char* implementation = nullptr;   // the Linux implementation name(s) of the IpBlocks.md table, e.g. "vcn_v4_0, jpeg_v4_0"
};
inline constexpr uint32_t kMaxBlocks = 20;
struct BlockList {
  BlockEntry blocks[kMaxBlocks];
  uint32_t count = 0;
  ArrayView<const BlockEntry> view() const { return ArrayView<const BlockEntry>(blocks, count); }
  const BlockEntry* find(BlockGroup group) const;
};

enum class BlockListError : uint8_t {
  kNone,
  kNoGc,                 // the table has no GC entry: nothing to select COMMON, GMC and GFX by
  kUnknownVersion,       // a block every device needs (COMMON, GMC, IH, PSP, SMC, GFX, SDMA, MES) has a version the tables do not list
  kTooManyBlocks,
};
struct BlockListOptions {
  bool virtual_function = false;
  FirmwareLoadMethod load_method = FirmwareLoadMethod::kPsp;
};
struct BlockListResult {
  BlockListError error = BlockListError::kNone;
  BlockGroup failed_group = BlockGroup::kCommon;   // with kUnknownVersion
  Ip failed_ip = Ip::kGc;
  IpVersion failed_version;
};
// The implementation row of (group, IP, version), comparing major.minor.revision; nullptr when the table lists none.
const ImplementationRow* find_implementation(BlockGroup group, Ip ip, IpVersion version);
// Builds the ordered block list. Optional blocks (display, RAS, multimedia, VPE, UMSCH_MM, ISP, UALINK) whose IP is absent or whose version
// is not listed are left out; so are VCN and JPEG when every VCN instance is harvested.
BlockListResult build_block_list(const DiscoveryTable& table, const HarvestState& harvest, const BlockListOptions& options, BlockList* out);

}  // namespace hardware::amd_core
