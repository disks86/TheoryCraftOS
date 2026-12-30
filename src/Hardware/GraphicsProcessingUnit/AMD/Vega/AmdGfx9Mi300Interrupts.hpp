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

// The one IH of the MI300 family (docs/Hardware/AMD/Vega.Mi300.md 6): what an IV entry's node ID means and where each entry goes.
//   - 6.1: node = 4 x AID + {0 the AID, 1 its first XCD, 2 its second XCD}; mod 4 = 3 is reserved;
//   - 6.4: retry faults (src_data[1] bit 7), their CAM index (src_data[2] & 0x3FF) and its release through the retry-CAM doorbell
//     (dword 0x346); the VM hub of a fault entry (VMC: MMHUB0(node / 4); UTCL2: the GFXHUB of the logical XCC of the node);
//   - 6.5: a compute partition's interrupt bitmap and whether it accepts an entry;
//   - 6.6 / 7.6: the XCC of a CP entry, and the logical SDMA engine of an SDMA entry (client slot + the node's AID; the VF that owns
//     only XCC 0 sees its engines as SDMA2 / SDMA3).
// The IH itself is AmdGfx9Ih built with ih_profile_mi300() at OSSSYS instance 0 and AmdGfx9Mi300Nbio as its IAmdGfx9IhNbio
// (mi300_osssys_base() gives the segment base). AmdgpuCore's fault_hub() takes the node as the XCC, which is wrong on these parts;
// mi300_fault_hub() is the MI300 form.
//
// Everything here is a pure function of its arguments.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Mi300Mmio.hpp"

namespace hardware::amd_gfx9 {

inline constexpr uint32_t kMi300IhNodeCount = 16;
inline constexpr uint32_t kMi300RetryFaultBit = 1u << 7;       // src_data[1]
inline constexpr uint32_t kMi300RetryCamIndexMask = 0x3FF;     // src_data[2]

struct Mi300IhNode {
  uint8_t aid = 0;
  bool xcd = false;          // an XCD of the AID rather than the AID itself
  uint8_t physical_xcc = 0;  // when xcd: 2 x AID + (0 first, 1 second XCD)
};
// Empty for node >= 16 or a reserved node (mod 4 = 3).
[[nodiscard]] Optional<Mi300IhNode> mi300_decode_ih_node(uint32_t node);
// The node of physical XCC m (4 x (m / 2) + 1 + (m & 1)) and of AID a (4 a); empty out of range.
[[nodiscard]] Optional<uint8_t> mi300_xcc_ih_node(uint32_t physical_xcc);
[[nodiscard]] Optional<uint8_t> mi300_aid_ih_node(uint32_t aid);

// 6.4.
constexpr bool mi300_is_retry_fault(const amd_core::IvEntry& iv) { return (iv.data[1] & kMi300RetryFaultBit) != 0; }
constexpr uint16_t mi300_retry_cam_index(const amd_core::IvEntry& iv) {
  return static_cast<uint16_t>(iv.data[2] & kMi300RetryCamIndexMask);
}
// Writes the CAM index to the retry-CAM doorbell (dword 0x346 of the doorbell BAR). False when the BAR is too small for it.
[[nodiscard]] bool mi300_release_retry_cam(driver::IRegisterSpace& doorbells, uint16_t cam_index);

// The VM hub index (Vega.Mi300.md 2.2: GFXHUB(n) = n, MMHUB0(i) = 8 + i) of a fault entry. Empty for another client, a reserved node,
// or a UTCL2 entry from a node that is not an XCD or whose XCC is absent.
[[nodiscard]] Optional<uint8_t> mi300_fault_hub(const Mi300Topology& topology, const amd_core::IvEntry& iv);

// 6.5: the bitmap of a partition holding the physical XCCs in `physical_xcc_mask`: for each m, (m odd ? 0b101 : 0b011) << 4 (m / 2).
[[nodiscard]] constexpr uint32_t mi300_partition_interrupt_bitmap(uint32_t physical_xcc_mask) {
  uint32_t bitmap = 0;
  for (uint32_t m = 0; m < kMi300MaxXcc; ++m) {
    const uint32_t present = 0u - ((physical_xcc_mask >> m) & 1u);
    bitmap |= present & (((m & 1u) != 0 ? 0b101u : 0b011u) << (4 * (m / 2)));
  }
  return bitmap;
}
// Whether the partition (index `partition`, bitmap from above, owning VMIDs `vmid_mask`) accepts an entry. On a single-AID part every
// entry goes to partition 0.
[[nodiscard]] bool mi300_partition_accepts(const Mi300Topology& topology, uint32_t partition, uint32_t bitmap, uint32_t vmid_mask,
                                           const amd_core::IvEntry& iv);

// 6.6: the logical XCC of a CP (GRBM_CP) entry, from its node; empty when the node is not a present XCC.
[[nodiscard]] Optional<uint8_t> mi300_cp_entry_xcc(const Mi300Topology& topology, const amd_core::IvEntry& iv);
// 6.6 / 7.6: the logical SDMA engine of an SDMA entry. Client SDMA0 0x08, SDMA1 0x09, SDMA2 0x01, SDMA3 0x04 give slot 0-3; the
// engine is physical slot + 4 x AID(node), as a logical engine. `vf_xcc0_only`: a VF whose XCC mask is 0x1, whose engines report as
// SDMA2 / SDMA3 for engines 0 / 1.
[[nodiscard]] Optional<uint8_t> mi300_sdma_entry_engine(const Mi300Topology& topology, const amd_core::IvEntry& iv, bool vf_xcc0_only);

// The OSSSYS segment-0 base of instance 0 (the IH registers), for AmdGfx9Ih's profile constructor.
[[nodiscard]] Optional<uint32_t> mi300_osssys_base(const AmdGfx9Mi300Mmio& mmio);

}  // namespace hardware::amd_gfx9
