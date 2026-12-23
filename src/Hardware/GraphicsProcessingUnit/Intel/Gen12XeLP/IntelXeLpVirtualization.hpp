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

// Virtualisation facts of Xe-LP (docs/Hardware/Intel/Gen12XeLP.md 13.6):
//
//  - SR-IOV capability: Tiger Lake and Alder Lake S, P and N (and Raptor Lake as their Alder Lake family), not Rocket Lake or DG1; it
//    needs GuC submission, so a part whose policy is execlists (Tiger Lake's i915 default) may enable it only with GuC submission on;
//  - whether the driver runs in a virtual function: VF_CAP_REG (0x1901f8) bit 0;
//  - the owning function's id in GGTT entry bits 11:2, so the physical function can give each function its own GGTT range.
// GVT-g does not exist on these parts. The provisioning protocol (VF bootstrap, relay, KLVs, VIRTUAL_CTRL_REG) is the GuCHuC unit's
// (docs/Hardware/Intel/GuCHuC.SrIov.md).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_xelp {

inline constexpr uint32_t kVfCapReg = 0x1901f8;
inline constexpr uint32_t kMaxFunctionId = 0x3FF;   // GGTT entry bits 11:2

// The part is on the SR-IOV list of 13.6.
bool sriov_capable(const XeLpFeatures& features);
// It is, and GuC submission is in use (13.6: SR-IOV requires it).
bool sriov_usable(const XeLpFeatures& features, bool guc_submission);

// Reads VF_CAP_REG: `*virtual_function` is bit 0. Dead for an all-ones read; NoWake when the register could not be read.
[[nodiscard]] intel_mem::MemStatus read_vf_capability(intel_mem::IntelMemUncore& uncore, bool* virtual_function);

// A GGTT entry with the owning function's id in bits 11:2 (0 the physical function, 1 to 1023 the virtual functions); the other bits
// unchanged. BadArgument for an id above 1023 or a part not on the SR-IOV list.
[[nodiscard]] intel_mem::MemStatus ggtt_entry_for_function(const XeLpFeatures& features, uint64_t entry, uint32_t function, uint64_t* out);
// The function id of an entry.
constexpr uint32_t ggtt_entry_function(uint64_t entry) { return static_cast<uint32_t>((entry >> 2) & kMaxFunctionId); }

}  // namespace hardware::intel_xelp
