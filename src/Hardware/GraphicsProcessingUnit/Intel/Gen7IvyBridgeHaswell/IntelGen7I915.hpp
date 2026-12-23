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

// What user space reads about a Gen7 GPU through the i915 interface (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 17,
// "Parameters user space reads"), as the MemoryAndSubmission unit's I915DeviceFacts that its GETPARAM / QUERY code answers from:
//
//   device ID and revision; LLC shared (Ivy Bridge, Haswell) or not (Bay Trail); the aliasing PPGTT (level 1); fences 32 / 16; the
//   topology of section 3 (slices x subslices, EUs evenly spread over the subslices); the engines (render, video, blitter, and on
//   Haswell video enhancement; context isolation on render once the default context exists, D5); the 12.5 MHz command-streamer
//   timestamp (and the OA timestamp on Haswell, the only chip with an OA unit); the command parser version of the wave 1 parser that
//   scans every Gen7 batch; the resource streamer not offered (GETPARAM 0, I915_EXEC_RESOURCE_STREAMER refused by the wave 1
//   execbuffer, both checked in IntelGen7I915Test); the memory regions (system memory; stolen memory kernel-private);
//
// and the GT frequency figures of the sysfs files (RP0, RP1, RPn, RPe, the soft limits, the requested and boost frequencies) in MHz.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Rps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Info.hpp"

namespace hardware::intel_gen7 {

inline constexpr uint32_t kGen7TimestampHz = 12'500'000;   // section 3: RING_TIMESTAMP ticks at 12.5 MHz on all three families

struct Gen7I915Options {
  bool render_context_image = false;   // the default render context exists (section 7 step 11): HAS_CONTEXT_ISOLATION
  uint64_t system_memory_bytes = 0;    // the system memory region (0: not reported)
  uint64_t system_memory_free = 0;
  uint64_t stolen_bytes = 0;           // stolen memory, kernel-private (0: none)
};

// Fills `*out`. False (and `*out` untouched) when the topology of the variant's chip does not fit the facts' masks.
[[nodiscard]] bool gen7_i915_facts(const Gen7Variant& variant, const Gen7I915Options& options, intel_mem::I915DeviceFacts* out);

struct Gen7FrequencyFacts {
  uint32_t rp0_mhz = 0, rp1_mhz = 0, rpn_mhz = 0, rpe_mhz = 0;
  uint32_t min_mhz = 0, max_mhz = 0;   // the soft limits
  uint32_t requested_mhz = 0;          // what RPS last asked for
  uint32_t overclock_max_mhz = 0;      // the real maximum (RP0 unless pcode reports overclocking)
};
// From RPS after read_limits(); every value 0 before.
Gen7FrequencyFacts gen7_frequency_facts(const IntelGen7Rps& rps);

}  // namespace hardware::intel_gen7
