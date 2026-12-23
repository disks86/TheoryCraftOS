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

// The i915 facts of a Sandy Bridge GT (docs/Hardware/Intel/Gen6SandyBridge.md section 17) for IntelMem's information ioctls:
//
//   CHIPSET_ID, REVISION       the PCI device and revision ID
//   NUM_FENCES_AVAIL           16 minus the fences pinned for scanout
//   HAS_BSD, HAS_BLT           1 (each engine as it was brought up; the blitter of a pre-production revision below 8 is not used,
//                              section 16, and then reads 0)
//   HAS_VEBOX, HAS_BSD2        0 (no such engines on this generation)
//   HAS_LLC                    1
//   HAS_ALIASING_PPGTT         1 with the aliasing PPGTT, 0 when the GT runs without it (answered here: IntelMem's table knows the
//                              platform, not the option)
//   HAS_SEMAPHORES             0 (ring-buffer submission has no scheduler)
//   CMD_PARSER_VERSION         0 (no parser on this generation)
//   HAS_GPU_RESET              1 (full reset only)
//   CS_TIMESTAMP_FREQUENCY     12,500,000
//   SUBSLICE_TOTAL, EU_TOTAL, SLICE_MASK   ENODEV: no fused topology is known for this generation
//   the execbuffer feature flags   1 (IntelMem's table)
//
// The regions: system memory (what the instance reports as installed), and stolen memory as a kernel-private region.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Info.hpp"

namespace hardware::intel_gen6 {

struct I915Inputs {
  uint8_t engine_mask = 0;            // bit n = Engine n brought up (IntelGen6Gt::engine_mask())
  bool default_context = false;       // the render engine's golden context exists (IntelGen6Gt::default_context_ready())
  bool aliasing_ppgtt = true;         // GtOptions::per_process_gtt
  uint32_t fences_pinned = 0;         // fences held by scanout
  uint64_t system_memory_bytes = 0;   // installed RAM (0: no system region reported)
  uint64_t system_memory_free = 0;
  uint64_t stolen_bytes = 0;          // the usable stolen memory (kernel private)
};

// The facts for one GT. BadArgument when more fences are pinned than exist or the engine mask names an engine that does not exist.
[[nodiscard]] intel_mem::MemStatus i915_facts(const Identity& identity, const I915Inputs& inputs, intel_mem::I915DeviceFacts* out);

// GETPARAM for this GT: HAS_ALIASING_PPGTT from the option, everything else from IntelMem's table. 0 and *value, or a negated errno.
[[nodiscard]] int32_t i915_getparam_value(const intel_mem::I915DeviceFacts& facts, bool aliasing_ppgtt, const intel_mem::IntelMemCaller& caller,
                                          int32_t param, int32_t* value);

}  // namespace hardware::intel_gen6
