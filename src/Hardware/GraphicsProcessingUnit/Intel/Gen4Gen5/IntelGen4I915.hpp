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

// The facts of a Gen4/G4X/Ironlake device behind the i915 GETPARAM and QUERY ioctls and the GEM object manager (docs/Hardware/Intel/
// Gen4Gen5.md section 17, with the identification of section 1 and the caching rules of 9.1), filled into MemoryAndSubmission's
// I915DeviceFacts and I915GemConfig:
//
//  - Identity: the PCI ID and revision; the platform facts make_i915_facts gives (no LLC, fences, secure batches on gen 2 to 5, full-GPU
//    reset, no PPGTT, ring-buffer submission without a scheduler, no command parser).
//  - Engines: the render engine, and on G4X/ILK the video (BSD) engine when it was brought up. Neither has a context image: the unit runs
//    without logical contexts (10.5, D7 of the status file), so each batch must emit all the state it depends on, as the reference
//    user-mode driver does anyway.
//  - The command-streamer clock (17): FSB / 4 on the 965 (0, "unknown", when the FSB frequency is not known), 10^9 / 1024 Hz on G4X (one
//    tick per 1024 ns), 1 MHz on Ironlake.
//  - Memory: one system-memory region; no topology (these parts report none, so EU_TOTAL and the topology query answer ENODEV).
//  - GEM: snooped ("system cached", 9.1) objects on G4X/ILK only; no GTT mmap while the aperture cannot be mapped write-combining
//    (integration request R6), the swizzle the core detected (9.4).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Gem.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Info.hpp"

namespace hardware::intel_gen4 {

struct Gen4I915Inputs {
  bool video_started = false;        // the video ring is up (G4X/ILK)
  uint64_t fsb_hz = 0;               // 965G/965GM: the FSB clock (MCHBAR CLKCFG); 0 when unknown
  uint64_t system_memory_bytes = 0;  // region class 0
  uint64_t system_memory_free = 0;
  bool vtd_active = false;
};

// 17's timestamp frequency in Hz (0 on the 965 without an FSB frequency).
uint32_t gen4_cs_timestamp_hz(Group group, uint64_t fsb_hz);

// The facts for GETPARAM and QUERY. BadArgument when the video engine is said to be up on a 965 (it has none), without system memory, or
// with more free memory than there is.
[[nodiscard]] MemStatus make_gen4_i915_facts(const DeviceRow& row, uint8_t revision, const Gen4I915Inputs& inputs,
                                             intel_mem::I915DeviceFacts* out);

// The GEM object manager's view of the device: snooping on G4X/ILK (9.1), the CPU's PAT, the swizzle of 9.4, and no aperture mappings
// (R6: the driver services cannot map BAR 2 write-combining).
intel_mem::I915GemConfig gen4_gem_config(Group group, const SwizzleModes& swizzle);

}  // namespace hardware::intel_gen4
