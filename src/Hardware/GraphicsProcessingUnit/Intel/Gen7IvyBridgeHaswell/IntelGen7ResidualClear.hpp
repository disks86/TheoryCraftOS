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

// The residual-clear batch (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 10 "Residual clear before a context switch"): a
// media-pipeline batch that runs the chip's clear kernel on every hardware thread, so that execution-unit registers and scratch left
// by one unprivileged context cannot be read by the next. One GGTT object holds the commands (from offset 0), the state area
// (kernel binary, surface state, binding table, interface descriptor) at `state_start`, and the surface the threads write at
// `surface_start`. It runs as a privileged batch after switching to the kernel's address space and default context; the ring side of
// that (switch, batch start, flush, invalidate) is IntelGen7Requests.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen7 {

// Byte offsets within the object.
struct ResidualClearLayout {
  uint32_t threads = 0, height = 0, width = 0;
  bool haswell_kernel = false;
  uint32_t command_dwords = 0;   // the command stream, MI_BATCH_BUFFER_END and its padding included
  uint32_t state_start = 0;      // round_up(1024 + threads x 64, 4096)
  uint32_t kernel = 0;           // = state_start (64-byte aligned)
  uint32_t surface_state = 0;    // 32-byte aligned after the kernel
  uint32_t binding_table = 0;    // 32-byte aligned after the surface state
  uint32_t descriptor = 0;       // 32-byte aligned after the binding table
  uint32_t surface_start = 0;    // state_start + 4096
  uint32_t total = 0;            // surface_start + height x width
};
ResidualClearLayout residual_clear_layout(const Gen7Variant& variant);

// Writes the whole object for the chip into `buffer` (its CPU view; at least layout.total bytes) mapped at GGTT address `ggtt` (page
// aligned, the object below 4 GiB). Every byte the layout does not name is 0. BadArgument for a misaligned address, an object that
// would pass 4 GiB, or a buffer that is too small (nothing is written then).
[[nodiscard]] intel_mem::MemStatus build_residual_clear(const Gen7Variant& variant, uint32_t ggtt, ArrayView<uint32_t> buffer);

}  // namespace hardware::intel_gen7
