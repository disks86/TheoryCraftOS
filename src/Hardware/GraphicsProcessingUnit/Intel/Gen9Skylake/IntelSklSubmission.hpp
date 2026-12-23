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

// Execlist submission on Gen9 (docs/Hardware/Intel/Gen9Skylake.md 10.1 to 10.3), on the memory-and-submission unit's execlist engine:
//
//  - gen9_descriptor(): the 64-bit context descriptor of 10.1 (valid, addressing mode 3 for the 48-bit PPGTT or 1 for the 32-bit one,
//    privileged bit 8, the image's GGTT address in 31:12, a 21-bit software ID in 52:32, bits 54:53 and the group ID zero; force
//    restore only when asked, force page-directory restore never: the 4-level tables are reread through the PML4 in the image). A
//    normal context's low dword is image | 0x119.
//  - The status-buffer event bits of 10.3 and the read-pointer write of step 3.
//
// The ELSP protocol (four dwords, element 1 first; never the same context twice; a lite restore of the running context) and the
// interpretation of the six-entry buffer (bit 0 or 1: the pending list is now active; anything else: the head of the active list is
// done) are IntelMemExeclistEngine's; IntelSklSubmissionTest checks them against 10.2 and 10.3 for Gen9.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_skl {

inline constexpr uint32_t kDescriptorLow48Bit = 0x119u;     // valid | mode 3 << 3 | privileged
inline constexpr uint32_t kSoftwareIdBits = 21;
inline constexpr uint32_t kElspOffset = 0x230;             // engine relative
inline constexpr uint32_t kCsbEntries = 6;
inline constexpr uint32_t kCsbFirstDword = 0x10;            // status page dwords 0x10 + 2n (low) and 0x11 + 2n (context ID)

// Context status buffer event bits (10.3, low dword).
namespace csb {
inline constexpr uint32_t kIdleToActive = 1u << 0;
inline constexpr uint32_t kPreempted = 1u << 1;
inline constexpr uint32_t kElementSwitch = 1u << 2;
inline constexpr uint32_t kActiveToIdle = 1u << 3;
inline constexpr uint32_t kContextComplete = 1u << 4;
inline constexpr uint32_t kLiteRestore = 1u << 15;
}  // namespace csb

struct Gen9DescriptorConfig {
  uint64_t image_ggtt = 0;      // the context object (page 0, the per-process status page): page aligned, below 4 GiB
  uint32_t software_id = 0;     // 21 bits, unique between the two elements of a submission
  bool legacy_32bit = false;    // addressing mode 1 (three-level tables, four PDP registers) instead of 3
  bool force_restore = false;   // bit 2: a full restore where a lite restore would happen (WaIdleLiteRestore)
};

// BadArgument for an unaligned or high image address or an ID wider than 21 bits; Unsupported for a device that is not Gen9.
[[nodiscard]] intel_mem::MemStatus gen9_descriptor(const IntelSklIdentity& identity, const Gen9DescriptorConfig& config, uint64_t* descriptor);

// 10.3 step 3: CONTEXT_STATUS_PTR value that moves only the read pointer (bits 10:8, mask bits 26:24) to entry `read` (0 to 5).
constexpr uint32_t csb_read_pointer_write(uint32_t read) { return 0x07000000u | ((read % kCsbEntries) << 8); }

}  // namespace hardware::intel_skl
