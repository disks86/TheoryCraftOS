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

// The Gen11 facts behind the i915 GETPARAM and QUERY ioctls (docs/Hardware/Intel/Gen11IceLake.md section 17), filled into intel_mem's
// I915DeviceFacts from what the unit found: the PCI ID and revision, the fused topology (one slice, its subslices and EUs), the engines
// it brought up in the uabi order (render, copy, video by physical instance, video enhancement) with their capabilities (HEVC on every
// VDBOX, SFC on the VDBOX with SFC access and on the VEBOX), the measured command-streamer clock and the memory regions. And the gen 11
// context SSEU parameter turned into the context image's R_PWR_CLK_STATE value (15.4), including the OA configuration of section 17.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Context.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Info.hpp"

namespace hardware::intel_icl {

struct IclI915Inputs {
  uint32_t engines_started = 0;      // IclEngine bits of the engines whose bring-up (7.4) and default image succeeded
  uint32_t cs_timestamp_hz = 0;      // measured (7.2, 18 item 10)
  uint32_t rpm_config0 = 0;          // for the OA timestamp frequency
  uint64_t system_memory_bytes = 0;  // region class 0
  uint64_t system_memory_free = 0;
  uint64_t stolen_bytes = 0;         // kernel-private, not reported
  // HUC_STATUS (17): IntelIclUc::huc_user_status() when the GuC was wanted; -EOPNOTSUPP (the HuC is supported on Gen11 but not
  // loaded, the reference's default) otherwise.
  int32_t huc_status = -intel_mem::err::kOpNotSupp;
};

// The facts for GETPARAM and QUERY. BadArgument when an engine is started that the topology does not have, without a timestamp
// frequency, or without system memory.
[[nodiscard]] intel_mem::MemStatus make_icl_i915_facts(const IclDevice& device, const IclTopology& topology, const IclI915Inputs& inputs,
                                                       intel_mem::I915DeviceFacts* out);

// I915_CONTEXT_PARAM_SSEU, after intel_mem's gen 11 validation (whole slice, all or half of the subslices, every EU): the context
// image's R_PWR_CLK_STATE value through rpcs_value(). BadArgument for a configuration the fuses do not have.
[[nodiscard]] intel_mem::MemStatus rpcs_for_sseu(const IclTopology& topology, const intel_mem::I915Sseu& sseu, uint32_t* value);
// The device's own configuration (every subslice and EU): what a context without the parameter gets.
intel_mem::I915Sseu default_sseu(const IclTopology& topology);
// Section 17: while an OA stream is open every context runs with one slice and half of its subslices, so counters are comparable.
intel_mem::I915Sseu oa_sseu(const IclTopology& topology);

}  // namespace hardware::intel_icl
