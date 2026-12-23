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

// The Xe-LP facts behind the i915 GETPARAM and QUERY ioctls (docs/Hardware/Intel/Gen12XeLP.md section 17), filled into the wave 1
// unit's I915DeviceFacts from what this unit found:
//
//  - the PCI ID and revision, the platform facts of intel_mem::make_i915_facts;
//  - the topology of 7.2 as 17 says the query reports it: one slice, the dual-subslices as "subslices" (up to the part's DSS count of
//    1.3), and in each present DSS the EUs of the EU-disable fuse;
//  - the engines brought up, in the uabi order (render, copy, video decode by physical box, VCS0 before VCS2, video enhancement): HEVC on
//    every decode box (13.1: each runs the HCP pipeline), SFC where 7.2 gives the box SFC access and on the enhancement box;
//  - the memory regions: system memory, DG1's local memory (4: LMEM below the GSM base, the CPU-visible part the BAR 2 size), stolen
//    memory as a kernel-private region;
//  - GuC submission and the HuC / PXP status the other units report (section 8, 13.3).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Info.hpp"

namespace hardware::intel_xelp {

// Bits of XeLpI915Inputs::engines_started.
inline constexpr uint32_t kStartedRcs0 = 1u << 0, kStartedBcs0 = 1u << 1, kStartedVcs0 = 1u << 2, kStartedVcs2 = 1u << 3,
                          kStartedVecs0 = 1u << 4;

struct XeLpI915Inputs {
  uint32_t engines_started = 0;      // kStarted* of the engines whose bring-up (7.3) and default image (7.1 step 14) succeeded
  uint32_t cs_timestamp_hz = 0;      // 15.1
  uint32_t rpm_config0 = 0;          // for the OA timestamp frequency
  uint64_t system_memory_bytes = 0;  // region class 0
  uint64_t system_memory_free = 0;
  uint64_t stolen_bytes = 0;         // kernel-private, not reported
  uint64_t local_memory_bytes = 0;   // DG1: the LMEM region (B2); 0 on integrated parts
  uint64_t local_memory_visible = 0; // DG1: the part the CPU reaches through BAR 2
  uint64_t local_memory_free = 0;
  bool guc_submission = false;       // the GuC runs the engines (section 8's policy, when the firmware loaded)
  int32_t huc_status = -intel_mem::err::kNoDev;   // HUC_STATUS as GETPARAM returns it: the GuCHuC unit's value, or a negated errno
  int32_t pxp_status = -intel_mem::err::kNoDev;   // PXP_STATUS likewise (13.3)
};

// The facts for GETPARAM and QUERY. BadArgument for an unidentified device, an engine started that the fuses do not have, no timestamp
// frequency, no system memory, more free than total, local memory on a part without it (or none on DG1), a visible part beyond the
// whole, or a topology the masks cannot hold.
[[nodiscard]] intel_mem::MemStatus make_xelp_i915_facts(const XeLpIdentity& identity, const XeLpTopology& topology, const XeLpI915Inputs& inputs,
                                                        intel_mem::I915DeviceFacts* out);

}  // namespace hardware::intel_xelp
