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

// The i915 device facts of a Gen8 GPU (docs/Hardware/Intel/Gen8Broadwell.md section 17): what the memory-and-submission unit's GETPARAM
// and QUERY answer for Broadwell and Cherryview.
//
//  - topology: the slice / subslice / EU masks of the fuses (5.9, as IntelGen8Topology decoded them), with the maximums of the fuse
//    registers (Broadwell 3 slices x 3 subslices x 8 EUs, Cherryview 1 x 2 x 8), not of the GT level;
//  - engines in the uabi order (render, copy, video 0 and 1, video enhance), only those the GT brought up, each with a context image
//    (17: "each context has its own register state for the engines"). Gen8 video engines report no HEVC or SFC capability;
//  - LLC true on Broadwell and false on Cherryview (17 "Coherency"), write-through with eDRAM;
//  - the command-streamer timestamp at 12 500 000 Hz (17 "Topology", 1.3), the OA timestamp the same;
//  - the memory regions: system memory, and stolen memory as a kernel-private region (Gen8 has no device-local memory).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Identity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Topology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Info.hpp"

namespace hardware::intel_gen8 {

struct Gen8I915Inputs {
  uint8_t revision = 0;                 // the PCI revision (17: the only revision identification user space gets)
  Gen8EngineMask engines_started = 0;   // the engines the GT brought up (a subset of gen8_engines(device))
  uint64_t system_memory_bytes = 0;     // the system-memory region
  uint64_t system_memory_free = 0;
  uint64_t stolen_bytes = 0;            // usable stolen memory (kernel-private); 0: none
};

// Fills `out` for the device. BadArgument for an engine the device does not have, a topology with no EU or wider than the fuse
// registers, a present subslice without EUs, masks that disagree with the EU count, no system memory, or more free than there is.
// `out` is untouched on failure.
[[nodiscard]] intel_mem::MemStatus make_gen8_i915_facts(const Gen8DeviceInfo& device, const Gen8Topology& topology,
                                                        const Gen8I915Inputs& inputs, intel_mem::I915DeviceFacts* out);

}  // namespace hardware::intel_gen8
