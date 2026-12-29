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

// Identification and topology of the MI300 family (GC 9.4.3, 9.4.4, 9.5.0): docs/Hardware/AMD/Vega.md 1.2 and 1.5, Vega.Mi300.md
// 2.1-2.3 and 7.1-7.2, registers from Vega.Mi300Registers.md.
//
//   - The chip is identified by the GC version of its IP discovery table (the PCI class is a processing accelerator, AmdgpuCore.PciIds.md);
//     the external revision is the PCI revision plus 0x46 (9.4.3, 9.4.4) or 0x50 (9.5.0).
//   - Mi300Topology holds the masks of present XCCs, SDMA engines and VCNs read from the discovery table, numbers them logically in mask
//     order (GET_INST), derives the present AIDs from the SDMA mask and maps IH node IDs to logical XCCs.
//   - Compute partitions (SPX/DPX/TPX/QPX/CPX) and memory partitions (NPS): status/capability decode, validity and compatibility rules,
//     the "auto" choice, the per-XCC CP_HYP_XCP_CTL value of a direct switch, the PSP spatial-partition command body, and the instance
//     masks and memory partition of one compute partition.
//   - Doorbell layout 1 (64-bit slots) and the NBIO 7.9 doorbell routing words (DOORBELL0_CTRL_ENTRY_n on NBIO 0, S2A_DOORBELL_ENTRY_n on
//     the owning AID), the SMN address of a register on another AID, and the XCC-local register offset used inside packets.
//
// Everything here is pure computation over values the caller read; nothing touches the hardware, so every function is safe from any
// context.
#pragma once
#include <stdint.h>
#include "Utility/Optional.hpp"

namespace hardware::amd_gfx9 {

// ---- Identification (Vega.md 1.2, 1.4) ----

enum class Mi300Gc : uint8_t { k943, k944, k950 };

// The MI300 GC version for a discovery GC entry, or empty for any other version (GC 9.0-9.4.2 are identified by PCI ID in AmdGfx9Chip).
[[nodiscard]] Optional<Mi300Gc> mi300_gc_from_version(uint8_t major, uint8_t minor, uint8_t revision);

// External revision: PCI revision + 0x46 (GC 9.4.3 / 9.4.4) or + 0x50 (GC 9.5.0).
[[nodiscard]] uint32_t mi300_external_revision(Mi300Gc gc, uint8_t pci_revision);

// SDMA firmware image shared by every engine (Vega.Mi300.md 7.3).
[[nodiscard]] const char* mi300_sdma_firmware(Mi300Gc gc);

// ---- Instances (Vega.md 1.5, Vega.Mi300.md 2.1) ----

inline constexpr uint32_t kMi300MaxXcc = 8;
inline constexpr uint32_t kMi300MaxSdma = 16;     // 4 per AID
inline constexpr uint32_t kMi300MaxAid = 4;
inline constexpr uint32_t kMi300SdmaPerAid = 4;
inline constexpr uint32_t kMi300GfxHubBase = 0;   // GFXHUB(n) = n
inline constexpr uint32_t kMi300MmHubBase = 8;    // MMHUB0(i) = 8 + i

// Physical instance of logical instance `logical` in `mask` (the logical-th set bit, lowest first), or empty when the mask has fewer
// set bits.
[[nodiscard]] Optional<uint8_t> mi300_physical_instance(uint32_t mask, uint32_t logical);

class Mi300Topology {
 public:
  // From the discovery masks. Empty when the XCC mask is 0 or has bits above 7, the SDMA mask has bits above 15, or the VCN mask has
  // bits above kMi300MaxAid - 1 (one VCN per AID).
  [[nodiscard]] static Optional<Mi300Topology> create(uint32_t xcc_mask, uint32_t sdma_mask, uint32_t vcn_mask);

  uint32_t xcc_mask() const { return xcc_mask_; }
  uint32_t sdma_mask() const { return sdma_mask_; }
  uint32_t vcn_mask() const { return vcn_mask_; }
  // AID 0 always; AID i >= 1 when its 4-bit group of the SDMA mask is 0xF, 0x3 or 0xC.
  uint32_t aid_mask() const { return aid_mask_; }
  uint32_t xcc_count() const { return static_cast<uint32_t>(__builtin_popcount(xcc_mask_)); }
  uint32_t sdma_count() const { return static_cast<uint32_t>(__builtin_popcount(sdma_mask_)); }
  uint32_t vcn_count() const { return static_cast<uint32_t>(__builtin_popcount(vcn_mask_)); }
  uint32_t aid_count() const { return static_cast<uint32_t>(__builtin_popcount(aid_mask_)); }

  [[nodiscard]] Optional<uint8_t> physical_xcc(uint32_t logical) const { return mi300_physical_instance(xcc_mask_, logical); }
  [[nodiscard]] Optional<uint8_t> physical_sdma(uint32_t logical) const { return mi300_physical_instance(sdma_mask_, logical); }
  // AID of logical SDMA engine e: physical engine / 4.
  [[nodiscard]] Optional<uint8_t> sdma_aid(uint32_t logical) const;
  // VM hub of logical XCC n (GFXHUB(n)) and of logical SDMA engine e (MMHUB0(its AID)).
  [[nodiscard]] Optional<uint8_t> xcc_vm_hub(uint32_t logical) const;
  [[nodiscard]] Optional<uint8_t> sdma_vm_hub(uint32_t logical) const;

  // Logical XCC of an IH node ID: (number of present XCCs among physical XCCs 0..node/2) - 1; empty when none is present there.
  [[nodiscard]] Optional<uint8_t> ih_node_to_xcc(uint32_t node_id) const;

  // NBIO init values (Vega.md 1.5): XCC_DOORBELL_FENCE on AID 0 = 0xFF & ~xcc_mask; other AIDs keep their value with SHUB_SLV_MODE set.
  uint32_t xcc_doorbell_fence_aid0() const { return 0xFFu & ~xcc_mask_; }

 private:
  uint32_t xcc_mask_ = 0;
  uint32_t sdma_mask_ = 0;
  uint32_t vcn_mask_ = 0;
  uint32_t aid_mask_ = 0;
};

inline constexpr uint32_t kMi300XccDoorbellFenceShubSlvMode = 1u << 16;
inline constexpr uint32_t kMi300GfxIntMonitorMask = 0x7FF;  // BIFC_GFX_INT_MONITOR_MASK
// The MMIO remap hole for the HDP flush (Vega.md 1.5).
inline constexpr uint32_t kMi300MmioRemapOffset = 0x1A000;

// XCC_DOORBELL_FENCE value for an AID other than 0, from its current value.
[[nodiscard]] constexpr uint32_t mi300_xcc_doorbell_fence_other_aid(uint32_t current) {
  return current | kMi300XccDoorbellFenceShubSlvMode;
}

// SMN address of a register (byte offset) on AID `aid`, for the PCIE_INDEX2/DATA2 path (Vega.Mi300.md 2.1). AID 0 is reached through
// its MMIO window and has no SMN form here; empty for aid 0 or aid >= 4.
[[nodiscard]] Optional<uint64_t> mi300_smn_address(uint32_t register_byte_offset, uint32_t aid);

// ---- Compute and memory partitions (Vega.md 1.5) ----

enum class Mi300ComputeMode : uint8_t { kSpx = 0, kDpx = 1, kTpx = 2, kQpx = 3, kCpx = 4 };
enum class Mi300MemoryMode : uint8_t { kNps1 = 1, kNps2 = 2, kNps3 = 3, kNps4 = 4, kNps6 = 6, kNps8 = 8 };

// Register indices (NBIO segment 2) and the GC CP_HYP_XCP_CTL (GC segment 1).
inline constexpr uint32_t kMi300RegPartitionMemCap = 0x0162;
inline constexpr uint32_t kMi300RegPartitionComputeStatus = 0x0163;
inline constexpr uint32_t kMi300RegPartitionMemStatus = 0x0164;
inline constexpr uint32_t kMi300RegCpHypXcpCtl = 0x5828;

// BIF_BX_PF0_PARTITION_COMPUTE_STATUS.PARTITION_MODE (bits 7:4); empty for a value above 4.
[[nodiscard]] Optional<Mi300ComputeMode> mi300_decode_compute_status(uint32_t value);
// The mode from XCC 0's CP_HYP_XCP_CTL.NUM_XCC_IN_XCP (bits 6:3): 1 XCC per partition is CPX (with more than one XCC), all XCCs is
// SPX, otherwise the partition count picks DPX/TPX/QPX. Empty for 0, for a count that does not divide the XCCs, or for a count that
// gives no mode.
[[nodiscard]] Optional<Mi300ComputeMode> mi300_decode_xcp_ctl(uint32_t value, uint32_t xcc_count);

struct Mi300ComputeCaps {
  bool spx = false, dpx = false, tpx = false, qpx = false, cpx = false;
  uint8_t cpx_availability = 0;  // bits 17:10
  bool supports(Mi300ComputeMode mode) const;
};
[[nodiscard]] Mi300ComputeCaps mi300_decode_compute_caps(uint32_t value);

struct Mi300MemoryStatus {
  Mi300MemoryMode mode;
  bool change_requested;  // CHANGE_STATUE == 0x8: a switch was requested and needs a reset
};
// BIF_BX_PF0_PARTITION_MEM_STATUS: NPS_MODE (bits 11:4) one-hot, mode = lowest set bit + 1. Empty when the field is 0 or names a mode
// that does not exist (NPS5, NPS7).
[[nodiscard]] Optional<Mi300MemoryStatus> mi300_decode_memory_status(uint32_t value);
// BIF_BX_PF0_PARTITION_MEM_CAP: whether `mode` is supported.
[[nodiscard]] bool mi300_memory_mode_supported(uint32_t cap_value, Mi300MemoryMode mode);

// Number of compute partitions of a mode (CPX: one per XCC) and XCCs in each; empty when the XCCs do not split evenly.
[[nodiscard]] Optional<uint32_t> mi300_partition_count(Mi300ComputeMode mode, uint32_t xcc_count);
[[nodiscard]] Optional<uint32_t> mi300_xccs_per_partition(Mi300ComputeMode mode, uint32_t xcc_count);

// Compatible pairs: SPX-NPS1; DPX-NPS1/2; TPX-NPS1/4; QPX and CPX-NPS1/4, and NPS2 on GC 9.5.0.
[[nodiscard]] bool mi300_modes_compatible(Mi300Gc gc, Mi300ComputeMode compute, Mi300MemoryMode memory);
// Validity of a compute mode: the memory mode is compatible and SPX any count; DPX divisible by 4; TPX divisible by 3; QPX at least 2
// XCCs per partition; CPX more than one XCC.
[[nodiscard]] bool mi300_compute_mode_valid(Mi300Gc gc, Mi300ComputeMode compute, Mi300MemoryMode memory, uint32_t xcc_count);
// "Auto": SPX for 1 memory partition; CPX when memory partitions = XCCs; CPX (TPX on an APU) when memory partitions = XCCs / 2; DPX
// for 2 memory partitions on a discrete part. Empty when no rule applies or the chosen mode is not valid.
[[nodiscard]] Optional<Mi300ComputeMode> mi300_auto_compute_mode(Mi300Gc gc, Mi300MemoryMode memory, uint32_t xcc_count, bool apu);

// CP_HYP_XCP_CTL for logical XCC i of a direct switch (no PSP): NUM_XCC_IN_XCP = XCCs per partition, VIRTUAL_XCC_ID = i mod that.
[[nodiscard]] Optional<uint32_t> mi300_xcp_ctl_value(Mi300ComputeMode mode, uint32_t xcc_count, uint32_t logical_xcc);

// PSP ring command GFX_CMD_ID_SRIOV_SPATIAL_PART (FirmwarePspSmu.md 6.4): body {mode = number of partitions, 0, 0, 0}.
inline constexpr uint32_t kPspCmdSpatialPartition = 0x27;
struct Mi300SpatialPartitionCommand {
  uint32_t command_id = kPspCmdSpatialPartition;
  uint32_t body[4] = {};
};
[[nodiscard]] Optional<Mi300SpatialPartitionCommand> mi300_spatial_partition_command(Mi300ComputeMode mode, uint32_t xcc_count);

// Logical instance masks of compute partition p (Vega.Mi300.md 2.3) and its memory partition.
struct Mi300PartitionInstances {
  uint32_t xcc_mask = 0;   // also its GFXHUBs
  uint32_t sdma_mask = 0;
  uint32_t vcn_mask = 0;
};
[[nodiscard]] Optional<Mi300PartitionInstances> mi300_partition_instances(const Mi300Topology& topology, Mi300ComputeMode mode,
                                                                          uint32_t partition);
// Memory partition of compute partition p: (first XCC / XCCs per partition) / (compute partitions per memory partition). Empty when
// the compute partitions do not split evenly over the memory partitions. (The APU native mode takes it from ACPI NUMA data instead.)
[[nodiscard]] Optional<uint32_t> mi300_partition_memory_range(Mi300ComputeMode mode, Mi300MemoryMode memory, uint32_t xcc_count,
                                                              uint32_t partition);

// ---- Doorbell layout 1 (Vega.md 1.5, Vega.Mi300.md 7.1) ----
// 64-bit slots; the dword index is twice the slot.

inline constexpr uint32_t kMi300DoorbellXccStride = 0x20;
inline constexpr uint32_t kMi300DoorbellHiq = 0x001;
inline constexpr uint32_t kMi300DoorbellDiq = 0x002;
inline constexpr uint32_t kMi300DoorbellMecRingFirst = 0x008;
inline constexpr uint32_t kMi300DoorbellMecRings = 8;
inline constexpr uint32_t kMi300DoorbellUserQueueFirst = 0x010;
inline constexpr uint32_t kMi300DoorbellUserQueueLast = 0x01F;
inline constexpr uint32_t kMi300DoorbellSdmaFirst = 0x100;
inline constexpr uint32_t kMi300DoorbellSdmaStride = 10;  // slots per engine, a range of 20 dwords
inline constexpr uint32_t kMi300DoorbellSdmaLast = 0x19F;
inline constexpr uint32_t kMi300DoorbellIhRing0 = 0x1A0;
inline constexpr uint32_t kMi300DoorbellIhRing1 = 0x1A1;
inline constexpr uint32_t kMi300DoorbellIhRetryCam = 0x1A3;
inline constexpr uint32_t kMi300DoorbellVcnFirst = 0x1B0;
inline constexpr uint32_t kMi300DoorbellVcnLast = 0x1E8;
inline constexpr uint32_t kMi300DoorbellMaxAssignment = 0x1E8;

[[nodiscard]] Optional<uint32_t> mi300_doorbell_kiq(uint32_t logical_xcc);
[[nodiscard]] Optional<uint32_t> mi300_doorbell_hiq(uint32_t logical_xcc);
[[nodiscard]] Optional<uint32_t> mi300_doorbell_diq(uint32_t logical_xcc);
[[nodiscard]] Optional<uint32_t> mi300_doorbell_kernel_compute_ring(uint32_t logical_xcc, uint32_t ring);
// First and last user-queue slot of an XCC.
[[nodiscard]] Optional<uint32_t> mi300_doorbell_user_queue_first(uint32_t logical_xcc);
[[nodiscard]] Optional<uint32_t> mi300_doorbell_user_queue_last(uint32_t logical_xcc);
[[nodiscard]] Optional<uint32_t> mi300_doorbell_sdma(uint32_t logical_engine);
[[nodiscard]] constexpr uint32_t mi300_doorbell_dword(uint32_t slot) { return slot * 2; }

// ---- NBIO 7.9 doorbell routing (Vega.Mi300.md 7.2) ----

inline constexpr uint32_t kMi300RegDoorbell0CtrlEntry0 = 0xCD00;   // NBIO segment 8, entry n at + n
inline constexpr uint32_t kMi300RegS2aDoorbellEntryCtrl0 = 0x7A80;  // NBIO segment 5, entry n at + n (n = 1..6)

struct Mi300S2aEntry {
  bool enable = false;
  uint8_t awid = 0;            // 5 bits
  bool fence_enable = false;
  uint16_t range_offset = 0;   // 10 bits
  uint8_t range_size = 0;      // 8 bits
  uint8_t awaddr_31_28 = 0;    // 4 bits
};
// Packs with the ENTRY_1 field layout, shared by all six S2A registers.
[[nodiscard]] uint32_t mi300_s2a_value(const Mi300S2aEntry& entry);
// DOORBELL0_CTRL_ENTRY_n: RANGE_OFFSET [9:0], RANGE_SIZE [14:10], FENCE_ENABLE [20:16].
[[nodiscard]] Optional<uint32_t> mi300_doorbell0_value(uint32_t range_offset_dwords, uint32_t range_size, uint32_t fence_enable);

struct Mi300DoorbellRoute {
  uint32_t doorbell0_register = 0;  // NBIO 0, segment 8 register index
  uint32_t doorbell0_value = 0;
  uint8_t s2a_aid = 0;              // AID whose S2A register is written
  uint32_t s2a_register = 0;        // segment 5 register index on that AID
  uint32_t s2a_value = 0;
};
// SDMA logical engine e: DOORBELL0_CTRL_ENTRY_(1 + d mod 4) + 4a = (0x200 + 20 e) | size 20; S2A ENTRY_{1,2,5,6} on AID a.
[[nodiscard]] Optional<Mi300DoorbellRoute> mi300_sdma_doorbell_route(const Mi300Topology& topology, uint32_t logical_engine);
// IH (instance 0 only): ENTRY_0 = 0x340 | size 8 and S2A ENTRY_3 = ENABLE, size 8; size 0 in both without doorbells.
[[nodiscard]] Mi300DoorbellRoute mi300_ih_doorbell_route(bool use_doorbell);
// VCN on AID a: ENTRY_17 + a = doorbell dword | size (9, 0xB on GC 9.5.0) | fence 0x4 when a > 0; S2A ENTRY_4 on AID a = ENABLE,
// AWID 4, RANGE_OFFSET 4, size, AWADDR 4. Empty for a >= 4 or a dword index above 10 bits.
[[nodiscard]] Optional<Mi300DoorbellRoute> mi300_vcn_doorbell_route(Mi300Gc gc, uint32_t aid, uint32_t vcn_doorbell_dword);

// ---- Registers inside packets (Vega.md 1.5) ----
// The CP of an XCC sees its own GC registers at the XCC-local offset: a register whose low 16 bits fall in 0x2000-0x33FF or
// 0xA000-0xFFFF is emitted as those low 16 bits; any other register keeps its full offset.
[[nodiscard]] constexpr uint32_t mi300_packet_register_offset(uint32_t reg) {
  const uint32_t low = reg & 0xFFFFu;
  const bool local = (uint32_t(low - 0x2000u) < 0x1400u) | (low >= 0xA000u);
  return local ? low : reg;
}

// ---- Golden settings (Vega.md 1.5, GC 9.4.3, bare metal) ----
inline constexpr uint32_t kMi300RegGbAddrConfig = 0x063E;
inline constexpr uint32_t kMi300GbAddrConfig = 0x2A114042;
inline constexpr uint32_t kMi300RegTcpUtcl1Cntl2 = 0x12B6;
[[nodiscard]] constexpr uint32_t mi300_tcp_utcl1_cntl2(uint32_t current) { return (current & ~0xFFu) | 1u; }

}  // namespace hardware::amd_gfx9
