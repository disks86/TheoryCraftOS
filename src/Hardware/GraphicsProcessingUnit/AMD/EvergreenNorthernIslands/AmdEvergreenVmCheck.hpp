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

// The VM-mode command-stream checker of docs/Hardware/AMD/EvergreenNorthernIslands.md 10.7 (Cayman and Aruba). With VM the kernel
// relocates nothing: a GFX/compute IB is walked packet by packet and every packet that could write a privileged register is checked
// against the register whitelist; a DMA IB is walked by packet length and only the packets of the 10.7 table are accepted.
//
// Both checkers are pure functions of the IB words (and, for DMA, of whether the chip is on the Cayman path, which decides the
// Cayman-only copy forms). Every index is checked against the IB before it is read.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCs.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_evergreen {

// Why an IB was refused (every refusal is CsError::Invalid, -EINVAL, to user space).
enum class VmCheckReason : uint8_t {
  None,
  Truncated,        // a packet runs past the end of the IB, or a packet is too short for the dwords its rule reads
  Type0,            // type-0 register writes are never accepted
  Type1,            // type 1 does not exist
  Opcode,           // a type-3 opcode outside the accepted set
  SetBase,          // SET_BASE whose first body dword is not 1
  Register,         // a register the packet writes (or reads, CP_DMA) is not whitelisted
  ConfigRange,      // SET_CONFIG_REG outside 0x8000 - 0xABFF
  ByteCount,        // CP_DMA with a GDS, data or register side and a byte count that is not a multiple of 4
  AppendCount,      // SET_APPEND_CNT with a count other than 2 or a target outside GDS_APPEND_COUNT_0..11
  DmaPacket,        // a DMA packet outside the 10.7 table (or a Cayman-only form before Cayman)
};
const char* vm_check_reason_name(VmCheckReason reason);

struct VmCheckResult {
  amd_radeon::CsError error = amd_radeon::CsError::Ok;
  VmCheckReason reason = VmCheckReason::None;
  uint32_t word = 0;       // index of the header of the refused packet
  uint32_t reg = 0;        // Register: the register that was refused
  bool ok() const { return error == amd_radeon::CsError::Ok; }
};

namespace vm_check {
inline constexpr uint32_t kContextStart = 0x28000;      // every register from here on is accepted
inline constexpr uint32_t kConfigStart = 0x8000, kConfigEnd = 0xAC00;
inline constexpr uint32_t kWhitelistCount = 92;         // config registers of the 107 (the other 15 are context registers)
inline constexpr uint32_t kGdsAppendCount0 = 0x2872C;   // GDS_APPEND_COUNT_0; _1 .. _11 follow
inline constexpr uint32_t kGdsAppendCounters = 12;
inline constexpr uint32_t kOpDeallocState = 0x14;       // 10.2: Cayman only
}  // namespace vm_check

// `evergreen_vm_reg_valid`: every register at or above 0x28000, and the config registers of the 10.7 list.
bool vm_register_valid(uint32_t reg);
// The config registers of the list in ascending order (for the tests and the log).
ArrayView<const uint32_t> vm_config_whitelist();

// 10.7, GFX and compute IBs.
[[nodiscard]] VmCheckResult vm_check_gfx_ib(ArrayView<const uint32_t> ib);
// 10.7, DMA IBs. `chip` decides the Cayman-only forms (0x41, 0x49, 0x4D).
[[nodiscard]] VmCheckResult vm_check_dma_ib(const AmdEvergreenChip& chip, ArrayView<const uint32_t> ib);
// The length in dwords of the DMA packet whose header is `header` (0: not a packet of the table).
uint32_t vm_dma_packet_words(const AmdEvergreenChip& chip, uint32_t header);

}  // namespace hardware::amd_evergreen
