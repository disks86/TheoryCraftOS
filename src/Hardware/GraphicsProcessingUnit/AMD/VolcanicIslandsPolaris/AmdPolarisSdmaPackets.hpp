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
// The SDMA packet sequences of docs/Hardware/AMD/VolcanicIslandsPolaris.md 13.1 and 9.4 (SDMA 3.0/3.1 of Tonga to Polaris and Carrizo,
// SDMA 2.4 of Topaz), with the layouts of the Commands companion section 3 through the generated AmdPolarisPackets.hpp. The writer is
// AmdPolarisCommandWriter (AmdPolarisPm4.hpp), with the same whole-packet-or-nothing rule.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisPm4.hpp"

namespace hardware::amd_polaris {

inline constexpr uint32_t kSdmaRingAlignDwords = 16;          // submissions padded to 16 dwords
inline constexpr uint32_t kSdmaIbAlignDwords = 8;             // IBs padded to 8 dwords, 32-byte aligned
inline constexpr uint64_t kSdmaMaxCopyBytes = 0x3FFFE0;       // per COPY LINEAR / CONST_FILL packet
inline constexpr uint32_t kSdmaMaxWriteDwords = 0x3FFFFF;     // the WRITE count field (22 bits)
inline constexpr uint32_t kSdmaMaxGenerateEntries = 0x7FFFF;  // GEN_PTEPDE entries per packet: see the status file
inline constexpr uint32_t kSdmaBurstNopFeature = 20;          // SDMA feature version with burst NOP

// What changes between the SDMA generations and firmware versions.
struct SdmaConfig {
  bool hang_workaround_nop = true;   // SDMA 3.x: a NOP before every FENCE and POLL_REGMEM; false on Topaz's SDMA 2.4
  bool burst_nop = false;            // firmware feature version >= 20
  uint32_t engine = 0;               // 0 or 1: the HDP flush bit
};
SdmaConfig sdma_config(const ChipInfo& info, uint32_t engine, uint32_t feature_version);

// NOP padding until (`position` + written) is a multiple of `alignment` (power of two): a burst NOP when the firmware has it.
[[nodiscard]] bool sdma_pad(AmdPolarisCommandWriter& writer, const SdmaConfig& config, uint64_t position, uint32_t alignment);
// Run an IB: (2 - wptr) & 7 NOPs, then INDIRECT. `position` is the ring dword index the writer starts at. Address 32-byte aligned,
// length 1..0xFFFFF dwords.
[[nodiscard]] bool sdma_indirect(AmdPolarisCommandWriter& writer, uint64_t position, uint32_t vmid, uint64_t address, uint32_t dwords);
// Fence and TRAP (interrupt context 0). Address dword aligned (8 bytes for 64-bit sequences).
[[nodiscard]] bool sdma_fence(AmdPolarisCommandWriter& writer, const SdmaConfig& config, uint64_t address, uint64_t sequence, bool bits64);
// Wait until the dword at `address` equals `sequence`.
[[nodiscard]] bool sdma_pipeline_sync(AmdPolarisCommandWriter& writer, const SdmaConfig& config, uint64_t address, uint32_t sequence);
[[nodiscard]] bool sdma_hdp_flush(AmdPolarisCommandWriter& writer, const SdmaConfig& config);
// SRBM_WRITE with byte-enable 0xF.
[[nodiscard]] bool sdma_write_register(AmdPolarisCommandWriter& writer, uint32_t register_index, uint32_t value);
// 9.4 from an SDMA ring.
[[nodiscard]] bool sdma_vm_flush(AmdPolarisCommandWriter& writer, const SdmaConfig& config, uint32_t vmid, uint64_t directory_address);
// COPY LINEAR of 1..0x3FFFE0 bytes.
[[nodiscard]] bool sdma_copy(AmdPolarisCommandWriter& writer, uint64_t source, uint64_t destination, uint64_t bytes);
// CONST_FILL of 1..0x3FFFE0 bytes (destination and length dword aligned).
[[nodiscard]] bool sdma_fill(AmdPolarisCommandWriter& writer, uint64_t destination, uint32_t pattern, uint64_t bytes);
// Copies or fills of any length, split into packets of at most 0x3FFFE0 bytes; returns false (writer failed, nothing kept) when the
// writer has no room for all of them.
[[nodiscard]] bool sdma_copy_all(AmdPolarisCommandWriter& writer, uint64_t source, uint64_t destination, uint64_t bytes);
[[nodiscard]] bool sdma_fill_all(AmdPolarisCommandWriter& writer, uint64_t destination, uint32_t pattern, uint64_t bytes);
// WRITE LINEAR of dwords to memory (the ring test writes one).
[[nodiscard]] bool sdma_write_memory(AmdPolarisCommandWriter& writer, uint64_t destination, ArrayView<const uint32_t> values);
// Page-table updates: copy `count` PTEs from another table, write explicit ones, or generate first + n * increment | flags.
[[nodiscard]] bool sdma_copy_ptes(AmdPolarisCommandWriter& writer, uint64_t source, uint64_t destination, uint32_t count);
[[nodiscard]] bool sdma_write_ptes(AmdPolarisCommandWriter& writer, uint64_t destination, ArrayView<const uint64_t> entries);
[[nodiscard]] bool sdma_generate_ptes(AmdPolarisCommandWriter& writer, uint64_t destination, uint64_t first, uint32_t increment,
                                      uint64_t flags, uint32_t count);
// The ring test packet: WRITE LINEAR of 0xDEADBEEF to `slot`.
[[nodiscard]] bool sdma_ring_test(AmdPolarisCommandWriter& writer, uint64_t slot);

}  // namespace hardware::amd_polaris
