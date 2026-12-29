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

// The facts a Gen9 GT gives the i915 information ioctls (docs/Hardware/Intel/Gen9Skylake.md section 17), for the memory-and-submission
// unit's I915DeviceFacts (GETPARAM, the topology, engine and memory-region queries):
//
//   CHIPSET_ID, REVISION           the PCI device and revision IDs
//   HAS_LLC                        big core 1, LP 0 (1.3)
//   HAS_ALIASING_PPGTT             2 (full PPGTT: the platform table of the shared unit)
//   HAS_CONTEXT_ISOLATION          every engine brought up keeps its state per context (execlists, 7.3)
//   HAS_BSD2                       VCS1 present (GT3/GT4 after the FUSE2 media field)
//   SUBSLICE_TOTAL, EU_TOTAL, SLICE_MASK, SUBSLICE_MASK, the topology query   from the fuses (3.2)
//   HAS_POOLED_EU, MIN_EU_IN_POOL  LP parts with pooled EUs (3.2)
//   CS_TIMESTAMP_FREQUENCY         the timestamp clock (15.5) in Hz
//   HUC_STATUS                     the GuC unit's value when the GuC was wanted (8, IntelSklUc); -EOPNOTSUPP otherwise (15.9)
//   MMAP_GTT_COHERENT              big core only (1.3)
//   CMD_PARSER_VERSION             the shared unit's value for gen 9 (the blitter parser, 10.7)
//
// Engines: the engine query's capabilities follow the Media companion (section 1 and 7): HCP (HEVC) exists in VDBox 0 only, and the one
// SFC is reachable from VDBox 0 and VEBox 0.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Info.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapi.hpp"

namespace hardware::intel_skl {

struct IntelSklI915Inputs {
  EngineMask engines = 0;             // the engines that were brought up (IntelSklTopology::engines after the media fuse)
  uint64_t timestamp_hz = 0;          // the timestamp clock (IntelSklTimestamp::clock.hz())
  uint64_t system_memory_bytes = 0;   // the RAM the objects come from (the system region of the region query); 0: none reported
  uint64_t system_memory_free = 0;
  uint64_t stolen_bytes = 0;          // stolen memory (a kernel-private region, not reported)
  int32_t huc_status = -intel_mem::err::kOpNotSupp;   // IntelSklGt::huc_status()
};

// The uabi capabilities of an engine (I915_VIDEO_CLASS_CAPABILITY_HEVC, I915_VIDEO_AND_ENHANCE_CLASS_CAPABILITY_SFC).
uint64_t engine_capabilities(Engine engine);
// The user-visible class of an engine.
intel_mem::I915EngineClass i915_engine_class(Engine engine);

// Fills `out` for this device. BadArgument when the engine mask has no render engine, the timestamp clock is unknown or above the int32
// range of GETPARAM, or a mask does not fit the shared tables; nothing in `out` is valid then.
[[nodiscard]] intel_mem::MemStatus make_skl_i915_facts(const IntelSklIdentity& identity, const IntelSklTopology& topology,
                                                       const IntelSklI915Inputs& inputs, intel_mem::I915DeviceFacts* out);

}  // namespace hardware::intel_skl
