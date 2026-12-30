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

// Identification of a GFX10.3 chip from its IP discovery table (docs/Hardware/AMD/Navi2x.md sections 1.2, 1.3, 4.2, 5.2, 13, 15.1,
// 15.2): the chip from the GC version, every block version the bring-up selects its sequences by, the GC and SMUIO segment bases (taken
// from the table: GC 10.3.6 and 10.3.7 have no base header), the SDMA instances and their register offsets, the VCN instances with the
// Navi 22 harvest quirk, and the reset method. A block whose version 1.3 does not list is refused here, before anything is written.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGfx.hpp"

namespace hardware::amd_navi2x {

enum class IdentifyStatus : uint8_t {
  kOk,
  kNoTable,           // the discovery table is not valid
  kNotGfx103,         // GC is missing or not 10.3.0-10.3.7
  kMissingBlock,      // a block the bring-up needs (HDP, MMHUB, NBIO, OSSSYS, SMUIO, MP1, SDMA0) is not listed
  kUnsupportedBlock,  // a block's version is not one 1.3 lists (its sequences would be guesses)
  kBadBases,          // GC or SMUIO without the segment bases the register tables need
};
const char* identify_status_name(IdentifyStatus status);

struct Navi2xIdentity {
  Chip chip = Chip::kUnknown;
  const ChipInfo* info = nullptr;
  IpVersion gc, hdp, mmhub, nbio, oss, smuio, mp1, sdma, vcn, dcn;
  IpVersion mp0, thm;               // 0.0.0 where the table lists no such block (the PSP and the THM layout are chosen by them)
  HdpSequences hdp_sequences = HdpSequences::kUnknown;
  MmhubSequences mmhub_sequences = MmhubSequences::kUnknown;
  MmhubClients mmhub_clients = MmhubClients::kUnknown;
  NbioSequences nbio_sequences = NbioSequences::kUnknown;
  SmuioSequences smuio_sequences = SmuioSequences::kUnknown;
  ResetMethod reset = ResetMethod::kBacoOrMode1;
  GcBases gc_bases;
  uint32_t smuio_segment0 = 0;      // the VBIOS ROM port (AtomBios.md 5.2: ROM_INDEX / ROM_DATA)
  uint32_t smuio_segment1 = 0;
  uint32_t nbio_segment5 = 0;       // REGS_ROM_OFFSET_CTRL (AtomBios.md 5.2); 0 where the table lists no sixth segment
  // Segment bases of the memory blocks (9.3, 9.4): MMHUB 0-2 (0 where the table lists no such segment), HDP 0 and ATHUB 0 (ATHUB 0 when
  // the table does not list the block: its gating step is then skipped).
  uint32_t mmhub_bases[3] = {};
  uint32_t hdp_base = 0;
  uint32_t athub_base = 0;
  uint32_t oss_bases[2] = {};       // OSSSYS segments 0 and 1 (0 where the table lists none)
  uint32_t sdma_instances = 0;
  uint32_t vcn_instances = 0;       // after harvest and the quirk
  uint32_t vcn_harvest_mask = 0;    // bit per instance
  uint32_t vcn_present_mask = 0;    // bit per instance: listed in the table and not harvested (13: instance 0 alone decodes AV1)
  bool vcn1_quirk_applied = false;
  // The VCN segment bases of each instance (4.2: 0 0x7800, 1 0x7E00 on every chip; taken from the table) and the codec-disable fuse of
  // the discovery VCN_INFO table (amd_core::kVcnFuse*, 0 where the table has none).
  uint32_t vcn_bases[2][2] = {};
  uint32_t vcn_codec_disable[2] = {};
  uint32_t display_pipes = 0;       // 0: no display block listed (a headless part)
  // The display IP's segment bases 0-2 from the table (DisplayCore.md 4: DCE_HWIP instance 0), `dcn_base_count` of them listed.
  uint32_t dcn_bases[3] = {};
  uint32_t dcn_base_count = 0;
  uint32_t clock_upper_word = 0, clock_lower_word = 0;
};

// `pci` gives the revision for the Navi 22 quirk.
[[nodiscard]] IdentifyStatus identify_from_discovery(const amd_core::DiscoveryTable& table, const amd_core::PciIdentity& pci,
                                                     Navi2xIdentity* out);

// 5.2: the dword index of an SDMA register for an instance, from its instance-0 index (GC segment 0 offset). Instances 2 and 3 exist on
// Navi 21 only and live in GC segment 2. False for an instance the chip does not have.
[[nodiscard]] bool sdma_register_word(const Navi2xIdentity& id, uint32_t instance, uint32_t segment0_index, uint32_t* word);
// The hypervisor-owned SDMA registers (GC segment 1 offsets 0x5880-0x5893): instance-0 offset + 0x20 x instance, always in segment 1.
[[nodiscard]] bool sdma_hyp_register_word(const Navi2xIdentity& id, uint32_t instance, uint32_t segment1_index, uint32_t* word);

}  // namespace hardware::amd_navi2x
